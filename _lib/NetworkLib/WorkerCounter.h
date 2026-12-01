#pragma once
#include <WinSock2.h>
#include <cstdint>
#include "Assert.h"

// 워커끼리 캐시 라인을 나누지 않게 64바이트 정렬
// 쓰는 워커는 하나라 Interlocked 없이 올린다
struct alignas(64) WorkerCounter
{
	volatile LONG64 RecvPacketCnt = 0;
	volatile LONG64 SendPacketCnt = 0;
	volatile LONG64 RecvCompleteCnt = 0;
	volatile LONG64 SendCompleteCnt = 0;
	volatile LONG64 SendBytes = 0;
	volatile LONG64 RecvBytes = 0;
	volatile LONG64 GqcsCallCnt = 0;
	volatile LONG64 IocpCompleteCnt = 0;
	volatile LONG64 SendSyncCnt = 0;
	volatile LONG64 SendPendingCnt = 0;
	volatile LONG64 SendSyncTicks = 0;
	volatile LONG64 SendPendingTicks = 0;
	volatile LONG64 RecvSyncCnt = 0;
	volatile LONG64 RecvPendingCnt = 0;
	volatile LONG64 RecvSyncTicks = 0;
	volatile LONG64 RecvPendingTicks = 0;
	volatile LONG64 SendWaitTicks = 0;
	volatile LONG64 SkipYieldCnt = 0;
};

// 쓰는 스레드가 하나뿐 - x64에서 정렬된 8바이트 읽기·쓰기는 한 번에 일어난다
inline void AddSingleWriter(volatile LONG64& counter, const int64_t value)
{
	counter = counter + value;
}

inline void CountIoResult(const int ret, const int err, const int64_t ticks,
	volatile LONG64* outSyncCnt, volatile LONG64* outSyncTicks,
	volatile LONG64* outPendingCnt, volatile LONG64* outPendingTicks)
{
	Assert(outSyncCnt != nullptr, "CountIoResult: outSyncCnt가 nullptr");
	Assert(outSyncTicks != nullptr, "CountIoResult: outSyncTicks가 nullptr");
	Assert(outPendingCnt != nullptr, "CountIoResult: outPendingCnt가 nullptr");
	Assert(outPendingTicks != nullptr, "CountIoResult: outPendingTicks가 nullptr");
	if (ret == 0)
	{
		AddSingleWriter(*outSyncCnt, 1);
		AddSingleWriter(*outSyncTicks, ticks);
	}
	else if (err == WSA_IO_PENDING)
	{
		AddSingleWriter(*outPendingCnt, 1);
		AddSingleWriter(*outPendingTicks, ticks);
	}
}
