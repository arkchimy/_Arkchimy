#pragma once
#include <WinSock2.h>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include "MonitorProtocol.h"
#include "NetStat.h"

struct MonitorAgentConfig
{
	std::string Host;
	int32_t Port = 0;
	std::string Key; // 출력하지 않는다
	std::string Name;
	eServerKind Kind = eServerKind::Game;
};

// 통계 스레드는 Post로 최신 표본을 넘기고 바로 돌아간다 - 모니터가 없거나 느려도 서버는 막히지 않는다
// 연결·보내기 모두 비블록 - 다 못 보내면 연결을 버리고 5초 뒤 다시 붙는다
class MonitorAgent final
{
public:
	~MonitorAgent();

	static bool LoadConfig(const char* serverCfgPath, const char* dbCfgPath, const char* nameKey, MonitorAgentConfig* outConfig);
	static void FillProcessValues(MonSample* outSample);
	static void FillNetValues(const NetStat& stat, const int64_t sessionCnt, MonSample* outSample);

	void Start(const MonitorAgentConfig& config);
	void Stop();
	void Post(const MonSample& sample); // 최신 표본 하나만 둔다 - 아직 못 보낸 것은 덮어쓴다
	void PrintLog(); // 1초 통계 줄을 다 찍은 뒤에 - 줄 중간에 끼어들지 않게

private:
	void run();
	void addLog(const std::string& line);
	bool connectOnce();
	bool sendAll(const char* data, const int32_t len);
	template <typename T>
	bool sendPacket(const T& body);
	void closeSocket();

	MonitorAgentConfig mConfig;
	SOCKET mSock = INVALID_SOCKET;
	ULONGLONG mNextConnectTick = 0;
	bool mbReported = false;
	std::string mSendError;

	std::mutex mLock;
	std::condition_variable mWake;
	MonSample mPending{};
	bool mbHasPending = false;
	std::string mLog;
	bool mbStopping = false;
	std::thread mThread;
};
