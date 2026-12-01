#pragma once
#include <atomic>
#include <ostream>
#include <vector>
#include "NetworkLib.h"
#include "EchoProtocol.h"
#include "Player.h"

// 에코 서버 - 라이브러리 시험용 컨텐츠
class EchoServer final : public NetworkLib
{
public:
	explicit EchoServer(const int32_t maxSession);
	~EchoServer() override;

	int64_t GetBadPacketCnt() const
	{
		return mBadPacketCnt;
	}

protected:
	void OnAccept(const uint64_t id, const SOCKADDR_IN& remoteAddr) override;
	void OnRecv(const uint64_t id, const char* payload, const int32_t len) override;
	void OnRelease(const uint64_t id) override;

private:
	Player& getPlayer(const uint64_t id);
	void onEchoReq(const uint64_t id, const char* payload, const int32_t len);
	void disconnectBadPacket(const uint64_t id);

	std::vector<Player> mPlayers; // 같은 인덱스는 이전 세션의 OnRelease가 끝난 뒤에만 다시 쓰인다
	std::atomic<int64_t> mBadPacketCnt = 0;
};

std::ostream& operator<<(std::ostream& out, const EchoServer& server);
