#pragma once
#include <WinSock2.h>
#include <cstdint>

enum : int32_t
{
	RECV_RING_SIZE = 16384, // 최대 패킷보다 커야 한다 - 완성된 패킷을 매번 다 꺼내므로 가득 차지 않는다
	SEND_RING_SIZE = 32768, // 가득 차면 세션을 끊는다
};

struct NetConfig
{
	USHORT Port = 0;
	bool bLoopbackOnly = false;
	int Backlog = 512;
	int WorkerCnt = 2;
	int IocpConcurrency = 0; // CreateIoCompletionPort의 동시 실행 수. 0이면 코어 수
	int SlotCnt = 2;
	int MaxSession = 1000;

	bool bGqcsEx = true;
	int GqcsBatch = 64;

	// IFS가 아닌 LSP가 있으면 Start가 끈다
	bool bSkipOnSuccess = true;

	// false: 수신 완료마다 보낸다. true: 한 번에 꺼낸 완료를 모두 처리한 뒤 보낸다
	bool bMergeSends = true;

	// 0이면 끔. WSASend가 이 시간(초) 넘게 끝나지 않은 세션을 끊는다
	int SendStallSec = 0;

	// [실험용] 수락한 소켓마다 SO_SNDBUF = 0
	bool bSendBufZero = false;

	// [시험 전용] 송신 완료를 처리하기 전에 이만큼(ms) 잠든다
	int TestSendCompleteDelayMs = 0;

	// 즉시 완료가 이 횟수 이어지면 차례를 IOCP 큐 뒤로 넘긴다. 0이면 상한 없음
	int SkipLoopLimit = 3;

	bool bTcpNoDelay = false;
};

struct NetError
{
	const char* Step = nullptr; // nullptr이면 오류 없음
	int32_t Code = 0;
};

// 필수 키: port, workerCnt, maxSession. 없는 키는 기본값 그대로
bool LoadNetConfig(const char* path, NetConfig* outConfig, NetError* outError);
