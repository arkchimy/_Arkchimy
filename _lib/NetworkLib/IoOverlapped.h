#pragma once
#include <WinSock2.h>

enum class eIoType
{
	Accept,
	Recv,
	Send,
	Release,
	RecvContinue, // 즉시 완료가 상한에 닿아 수신 차례를 큐 뒤로 넘긴 것. mRecvOv를 다시 쓴다
	None,
};

struct MyOverlapped : OVERLAPPED
{
	eIoType Type = eIoType::None;
};

struct AcceptOv : MyOverlapped
{
	SOCKET AcceptSocket = INVALID_SOCKET;
	char Buffer[64] = {};
};
