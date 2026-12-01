#pragma once
#include <WinSock2.h>
#include <cstdint>
#include <string>

namespace utility
{
	class Parser;
}

struct RedisConfig
{
	std::string Host = "127.0.0.1";
	int32_t Port = 6379;
	std::string Password;
};

bool LoadRedisConfig(const utility::Parser& parser, RedisConfig* outConfig);

// Redis 클라이언트 - 필요한 명령(AUTH·SET EX·GET·조건부 DEL)만 직접 구현. 한 번에 한 스레드만 쓴다
// 연결·응답은 1초 제한, 실패 뒤 5초는 바로 실패 - 멈춘 Redis가 스레드를 계속 붙잡지 않게
// SET·GET은 끊기면 다시 붙어 한 번 더, 지우기는 다시 하지 않는다
// 첫 지우기가 지우고 응답만 잃었으면 두 번째는 0을 돌려 진짜 사용자를 거절하므로
class RedisClient final
{
public:
	~RedisClient();

	bool Connect(const RedisConfig& config, std::string* outError);
	void Close();

	bool SetEx(const std::string& key, const std::string& value, const int32_t ttlSec);
	bool Get(const std::string& key, std::string* outValue, bool* outbFound);
	// EVAL로 한 번에 - 그사이 다른 쪽이 덮어쓴 값은 지우지 않는다
	bool DelIfEquals(const std::string& key, const std::string& value, int64_t* outRemovedCnt);

private:
	enum class eReply
	{
		Status,
		Error,
		Integer,
		Bulk,
		Nil,
	};

	bool connectSocket(std::string* outError);
	bool ensureConnected();
	bool command(const std::string* args, const int32_t argCnt, eReply* outType, std::string* outValue, int64_t* outInteger);
	bool sendAll(const std::string& data);
	bool readLine(std::string* outLine);
	bool readExact(const size_t size, std::string* outData);

	SOCKET mSock = INVALID_SOCKET;
	RedisConfig mConfig;
	std::string mRecvBuf;
	size_t mRecvPos = 0;
	uint64_t mRetryAfterTick = 0;
};
