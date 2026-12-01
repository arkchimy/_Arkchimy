#pragma once
#include <WinSock2.h>
#include <cstdint>
#include <mutex>
#include "IoOverlapped.h"
#include "NetConfig.h"
#include "RingBuffer.h"

constexpr int64_t RELEASE_FLAG = INT64_MIN; // 해제 작업을 넣은 뒤부터 다음 수락까지. 빈 슬롯도 이 값으로 시작

class Session
{
	friend class NetworkLib;

private:
	SOCKET mSock = INVALID_SOCKET;
	int32_t mIdx = 0;
	uint64_t mID = 0; // (세대 << 32) | 슬롯 - 슬롯을 다시 써도 이전 ID와 겹치지 않는다

	// 여러 스레드가 쓰는 변수는 Interlocked 함수로만 쓴다
	volatile LONG mbDisconnect = 0;
	volatile LONG mHoldCnt = 0; // 워커 밖 스레드가 붙잡은 수(오용 확인용)
	volatile LONG mbSendTarget = 0; // 어느 워커의 보낼 목록에 올라 있으면 1
	bool mbSendFlag = false; // 세션당 WSASend는 1건만
	int64_t mWsaSendQPC = 0; // 워커에 맡긴 동안은 INT64_MAX - 큐 대기를 송신 정체로 세지 않게

	MyOverlapped mRecvOv{};
	MyOverlapped mSendOv{};
	MyOverlapped mReleaseOv{};

	RingBuffer<RECV_RING_SIZE> mRecvBuf; // 수신은 세션당 1건이라 락 없음
	std::mutex mSendLock; // mSendBuf, mbSendFlag, mWsaSendQPC 보호
	RingBuffer<SEND_RING_SIZE> mSendBuf;

	// 걸린 I/O + 세션을 쓰는 스레드. 0이면 해제, 63번 비트 = 해제 표시
	alignas(64) volatile int64_t mIoCount = RELEASE_FLAG;
};
