#pragma once
#include <atomic>
#include <cstdint>

// select 스레드만 올리고 다른 스레드는 읽기만 한다(쓰는 스레드가 하나라 락 없음)
struct ClientStat
{
	std::atomic<int64_t> ConnectedCnt = 0;
	std::atomic<int64_t> ConnectCnt = 0;
	std::atomic<int64_t> ConnectFailCnt = 0;
	std::atomic<int64_t> BatchCnt = 0;
	std::atomic<int64_t> FinCloseCnt = 0;
	std::atomic<int64_t> RstCloseCnt = 0;
	std::atomic<int64_t> BadHeaderSentCnt = 0;
	std::atomic<int64_t> BadHeaderClosedCnt = 0;
	std::atomic<int64_t> BadHeaderSendFailCnt = 0;
	std::atomic<int64_t> PendingRecvBytes = 0;
	std::atomic<int64_t> StallClosedCnt = 0;
	std::atomic<int64_t> StallMinMs = 0;
	std::atomic<int64_t> StallMaxMs = 0;
	std::atomic<int64_t> UnexpectedCloseCnt = 0;
	std::atomic<int64_t> ShutdownTimeoutCnt = 0;
};
