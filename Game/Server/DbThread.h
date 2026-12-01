#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct MYSQL;

struct DbConfig
{
	std::string Host;
	int32_t Port = 3306;
	std::string User;
	std::string Password;
	std::string Database;
};

// DB 연결 하나 - 한 번에 한 스레드만 쓴다
class DbConn final
{
public:
	~DbConn();

	// 타임아웃을 건다 - DB가 응답하지 않아도 쓰는 스레드가 영영 멈추지 않게
	bool Connect(const DbConfig& config, const bool bCreateDatabase, std::string* outError);
	void Close();
	// logLabel을 주면 SQL 대신 그 설명만 남긴다 - 로그에 남기면 안 되는 값이 든 문장
	bool Exec(const std::string& sql, const char* logLabel = nullptr);
	bool Query(const std::string& sql, std::vector<std::vector<std::string>>* outRows);
	bool IsLost() const;
	bool Reconnect();

private:
	bool ensureConnected();
	bool queryOnce(const std::string& sql, std::vector<std::vector<std::string>>* outRows);
	void recordError(const std::string& sql, const char* logLabel);

	MYSQL* mConn = nullptr;
	DbConfig mConfig;
	bool mbLost = false;
};

// 요청은 넣은 순서대로 하나씩 - 같은 데이터를 바꾼 락 안에서 넣으면 DB에도 바꾼 순서대로 쓰인다
// 대기열 락은 가장 안쪽 - 잡은 채 다른 락을 잡지 않는다
class DbThread final
{
public:
	using Job = std::function<void(DbConn& conn)>;

	~DbThread();

	bool Connect(const DbConfig& config, std::string* outError);
	DbConn& GetStartupConn();
	void StartThread();
	// 부르기 전에 요청을 넣는 쪽을 모두 멈춘다 - 멈춘 뒤에 넣으면 코드 실수로 보고 멈춘다
	void Stop();

	void Post(Job job);
	void PostTransaction(std::vector<std::string> statements, const char* what);

	int64_t GetFailCnt() const;
	int64_t GetPendingCnt() const;

	// COMMIT 전에 끊겨 실패하면 다시 붙어 한 번 더, COMMIT 중에 끊기면 반영 여부를 몰라 다시 하지 않는다
	static bool RunTransaction(DbConn& conn, const std::vector<std::string>& statements, const char* what);

private:
	void run();

	DbConn mConn;
	mutable std::mutex mLock;
	std::condition_variable mWake;
	std::deque<Job> mJobs;
	bool mbStopping = false;
	bool mbExited = false;
	bool mbStarted = false;
	std::thread mThread;
	static std::atomic<int64_t> sFailCnt;
};
