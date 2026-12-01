#pragma once
#include <WinSock2.h>
#include <cstdint>

SOCKET CreateListenSocket(const USHORT port, const bool bLoopbackOnly, const int backlog, const char** outStep, int32_t* outErr);
