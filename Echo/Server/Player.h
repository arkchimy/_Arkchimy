#pragma once
#include <WinSock2.h>
#include <cstdint>

// 같은 세션의 콜백은 동시에 불리지 않으므로 락 없이 고친다
class Player
{
public:
	void Init(const uint64_t sessionID, const SOCKADDR_IN& remoteAddr);
	void Clear();
	uint64_t GetSessionID() const;

private:
	uint64_t mSessionID = 0;
	SOCKADDR_IN mRemoteAddr{};
};
