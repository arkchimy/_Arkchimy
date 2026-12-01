#pragma once
#include <WinSock2.h>

// RST로 닫는다 - TIME_WAIT 없이
void CloseReset(const SOCKET sock);

// IFS가 아니면 skip을 걸 때 완료를 놓칠 수 있다
bool IsIfsTcpSocket();
