#pragma once
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "NetworkLib.h"
#include "AdminProtocol.h"

class GameServer;

// 운영자 포트 - 같은 라이브러리로 띄운 두 번째 서버 객체
// 127.0.0.1에만 묶고 첫 패킷은 운영자 키 - 틀리거나 5초 안에 없으면 끊는다(빈 연결이 세션 칸을 차지하지 못하게)
// 명령은 GameServer가 DB 스레드에서 처리하고, 결과도 DB 스레드가 보낸다
class AdminServer final : public NetworkLib
{
public:
	AdminServer(GameServer* game, const std::string& adminKey, const int32_t maxSession);
	~AdminServer() override;

	bool StartAdmin(const NetConfig& config);
	void Shutdown();

protected:
	void OnAccept(const uint64_t id, const SOCKADDR_IN& remoteAddr) override;
	void OnRecv(const uint64_t id, const char* payload, const int32_t len) override;
	void OnRelease(const uint64_t id) override;

private:
	struct Slot
	{
		uint64_t SessionID;
		ULONGLONG AcceptTick;
		bool bAuthed;
	};

	Slot& getSlot(const uint64_t id);
	bool isAuthed(const uint64_t id);
	void onLoginReq(const uint64_t id, const char* payload, const int32_t len);
	void onBanReq(const uint64_t id, const char* payload, const int32_t len);
	void runAuthWatch();

	GameServer* const mGame;
	const std::string mAdminKey;
	std::mutex mLock;
	std::vector<Slot> mSlots;
	std::condition_variable mWatchWake;
	bool mbWatchStopping = false;
	std::thread mWatchThread;
};
