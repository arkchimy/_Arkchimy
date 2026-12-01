#pragma once
#include <WinSock2.h>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "MonitorProtocol.h"

struct ServerView
{
	std::string Name;
	eServerKind Kind = eServerKind::Game;
	eServerState State = eServerState::Online;
	std::deque<MonRateRow> Live;
};

struct EventView
{
	std::string Name;
	int64_t UnixMs = 0;
	std::string Text;
};

struct HistoryView
{
	std::string Name;
	bool bMinute = false;
	int64_t FromSec = 0;
	int64_t ToSec = 0;
	bool bLoading = false;
	bool bDbError = false;
	std::vector<MonRateRow> Rows;
};

// 받는 스레드 하나가 상태를 고치고, 화면(메인 스레드)은 Snapshot으로 복사해 그린다
class MonitorLink final
{
public:
	enum : int32_t
	{
		LIVE_KEEP_SEC = 600,
		EVENT_KEEP = 200,
		RETRY_MS = 2000,
		KEY_RETRY_MS = 10000,
		CONNECT_WAIT_STEPS = 15,
	};

	struct Snapshot
	{
		std::string Status;
		bool bConnected = false;
		std::vector<ServerView> Servers;
		std::vector<EventView> Events;
		HistoryView History;
		uint64_t HistoryVersion = UINT64_MAX;
	};

	~MonitorLink();

	void Start(const std::string& host, const int32_t port, const std::string& key);
	void Stop();
	void TakeSnapshot(Snapshot* outSnapshot);
	void RequestHistory(const std::string& name, const int64_t fromSec, const int64_t toSec, const bool bMinute);

private:
	void run();
	bool connectAndHello();
	bool recvAll(char* buf, const int32_t len);
	bool sendHistoryReqLocked();
	void onPacket(const char* payload, const int32_t len);
	ServerView& getServerLocked(const std::string& name);
	void closeSocket();

	std::string mHost;
	int32_t mPort = 0;
	std::string mKey;
	SOCKET mSock = INVALID_SOCKET;
	bool mbStopping = false;
	std::thread mThread;

	std::mutex mLock;
	std::mutex mSendLock;
	std::string mStatus = "연결 전";
	bool mbConnected = false;
	std::vector<ServerView> mServers;
	std::deque<EventView> mEvents;
	HistoryView mHistory;
	uint32_t mHistoryReqID = 0;
	int64_t mHistoryNextFrom = 0;
	uint64_t mHistoryVersion = 0;
	int32_t mRetryMs = RETRY_MS;
};
