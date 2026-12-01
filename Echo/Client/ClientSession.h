#pragma once
#include <WinSock2.h>
#include <cstdint>
#include <vector>
#include "EchoProtocol.h"
#include "PacketHeader.h"

constexpr int32_t MSG_SIZE = PACKET_HEADER_SIZE + static_cast<int32_t>(sizeof(EchoReq));
constexpr int32_t BATCH_MSG_CNT = 100;
constexpr int32_t BATCH_BUF_SIZE = MSG_SIZE * BATCH_MSG_CNT;
constexpr int32_t BURST_MSG_CNT = 5000;
constexpr int32_t BURST_BUF_SIZE = MSG_SIZE * BURST_MSG_CNT;
// 12와 공약수가 1이라 잘리는 위치가 매번 한 칸씩 밀린다
constexpr int32_t SEND_CHUNK_SIZE = 11;
constexpr int32_t SELECT_GROUP_SIZE = FD_SETSIZE;
// 수신 윈도우를 줄여 응답이 빨리 막히게
constexpr int STALL_RCVBUF_SIZE = 1024;
constexpr ULONGLONG STALL_CHECK_MS = 500;

static_assert(sizeof(EchoReq) == sizeof(EchoRes), "요청과 응답의 크기가 같아야 기대 응답을 같은 위치에 만들 수 있다");

enum class eSessionRole
{
	Normal,
	BadHeader,
	SendStall,
	Burst,
	           // 미수신 60KB는 라이브러리 약속(미수신 × 2 ≤ 링) 밖이다 - 끊기지 않는 것은 루프백 커널 버퍼 덕이지 안전하다는 근거가 아니다
};

enum class eSessionState
{
	Idle,
	Connecting,
	Sending,
	Receiving,
	WaitClose,
	StallWait,
	Paused,
	Done,
};

struct ClientSession
{
	eSessionRole Role = eSessionRole::Normal;
	eSessionState State = eSessionState::Idle;
	SOCKET Sock = INVALID_SOCKET;

	std::vector<char> SendBuf;
	std::vector<char> ExpectBuf;
	int32_t BatchSize = 0;
	int32_t SentSize = 0;
	int32_t RecvSize = 0;

	uint64_t NextValue = 0;
	ULONGLONG CloseTick = 0;
	ULONGLONG RetryTick = 0;
	uint32_t ConnectCnt = 0;
	ULONGLONG ConnectedTick = 0;
	ULONGLONG NextCheckTick = 0;
};
