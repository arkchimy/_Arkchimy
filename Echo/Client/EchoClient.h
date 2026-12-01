#pragma once
#include <WinSock2.h>
#include <atomic>
#include <random>
#include <thread>
#include "ClientConfig.h"
#include "ClientSession.h"
#include "ClientStat.h"

// 에코 시험 클라 - 세션 전부를 select 스레드 하나가 돌린다
class EchoClient
{
public:
	~EchoClient();

	bool Start(const ClientConfig& config);
	void Stop();

	void TogglePause();

	bool IsPaused() const
	{
		return mbPaused;
	}

	const ClientStat& GetStat() const
	{
		return mStat;
	}

private:
	void runSelectLoop();
	void handleEvent(ClientSession& session, const fd_set& readSet, const fd_set& writeSet, const fd_set& exceptSet);
	void updateIdle(ClientSession& session);
	void updatePaused(ClientSession& session);
	void updateStallWait(ClientSession& session);

	void createEchoMessages(ClientSession& session);
	void createBadHeader(ClientSession& session);
	void startConnect(ClientSession& session);
	void onConnected(ClientSession& session);
	void onSendable(ClientSession& session);
	void onReceivable(ClientSession& session);
	void onBatchDone(ClientSession& session);
	void startNextBatch(ClientSession& session);
	void onPausedReadable(ClientSession& session);
	void onWaitCloseReadable(ClientSession& session);
	void closeConnected(ClientSession& session, const bool bRst);

	ClientConfig mConfig;
	SOCKADDR_IN mServerAddr{};
	ClientStat mStat;
	std::atomic<bool> mbStopRequested = false;
	std::atomic<bool> mbPaused = false;
	std::mt19937 mRng{ 12345 };
	std::thread mSelectThread;
};
