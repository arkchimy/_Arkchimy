#pragma once
#include <cstdint>

// 누적값 - 1초 차분으로 초당 값을 만든다
struct NetStat
{
	int64_t AcceptCnt = 0;
	int64_t ReleaseCnt = 0;
	int64_t OverflowCnt = 0;
	int64_t SendStallCnt = 0;
	int64_t SessionFullCnt = 0;
	int64_t BadPacketCnt = 0;
	int64_t RecvPacketCnt = 0;
	int64_t SendPacketCnt = 0;
	int64_t RecvCompleteCnt = 0;
	int64_t SendCompleteCnt = 0;
	int64_t SendBytes = 0;
	int64_t GqcsCallCnt = 0;
	int64_t IocpCompleteCnt = 0;
	int64_t SendSyncCnt = 0;
	int64_t SendPendingCnt = 0;
	int64_t SendSyncTicks = 0;
	int64_t SendPendingTicks = 0;
	int64_t RecvSyncCnt = 0;
	int64_t RecvPendingCnt = 0;
	int64_t RecvSyncTicks = 0;
	int64_t RecvPendingTicks = 0;
	int64_t SendWaitTicks = 0;
	// 새 항목은 끝에 더한다 - 앞 항목의 위치를 바꾸지 않는다
	int64_t RecvBytes = 0;
	int64_t SkipYieldCnt = 0;
};
