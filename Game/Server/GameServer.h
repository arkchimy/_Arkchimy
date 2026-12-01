#pragma once
#include <atomic>
#include <functional>
#include <mutex>
#include <ostream>
#include <vector>
#include "NetworkLib.h" // 소켓 헤더를 먼저 - Windows.h가 먼저 들어오면 옛 winsock.h와 겹친다
#include "AccountTable.h"
#include "AdminProtocol.h"
#include "DbThread.h"
#include "GameDB.h"
#include "GameProtocol.h"
#include "GameRule.h"
#include "IntervalThread.h"
#include "Player.h"
#include "RedisClient.h"

// 게임 서버 - 로그인 서버가 준 세션 키로 입장(인증 분산)하고 계정 행을 읽거나 만든다. 컨텐츠는 방 하나의 채팅
class GameServer final : public NetworkLib
{
public:
	// gameDB·redis는 서버보다 오래 살아야 한다. redis는 DB 스레드만 쓴다
	GameServer(const int32_t maxSession, const GameRule& rule, GameDB* gameDB, RedisClient* redis);
	~GameServer() override;

	// 라이브러리 Stop 대신 이것을 부른다 - 감시 스레드 → 새 요청 막기 → DB 스레드 남은 일 → 라이브러리 Stop
	// DB 스레드는 입장 결과를 보내고 UnholdSession을 부르므로 라이브러리보다 먼저 멈춘다
	void Shutdown();

	int64_t GetBadPacketCnt() const
	{
		return mBadPacketCnt;
	}
	int64_t GetEntryTimeoutCnt() const
	{
		return mEntryTimeoutCnt;
	}
	int64_t GetIdleTimeoutCnt() const
	{
		return mIdleTimeoutCnt;
	}
	int64_t GetEntryAuthFailCnt() const
	{
		return mEntryAuthFailCnt;
	}
	int64_t GetEntryRejectCnt() const
	{
		return mEntryRejectCnt;
	}
	int64_t GetChatCnt() const
	{
		return mChatCnt;
	}
	int64_t GetOnlineCnt() const;
	int64_t GetAccountCnt() const;
	int64_t GetRoomMemberCnt() const;
	int64_t GetDbPendingCnt() const;
	int64_t GetDbFailCnt() const;

	// DB 스레드에서 하는 이유: 읽지 않은 계정은 DB에만 있는데, 계정을 읽는 입장도 DB 스레드라 그동안 메모리에 올라오지 않는다
	void AdminBan(const std::string& accountID, const int32_t minutes, const std::function<void(const AdminBanRes&)>& reply);

protected:
	void OnAccept(const uint64_t id, const SOCKADDR_IN& remoteAddr) override;
	void OnRecv(const uint64_t id, const char* payload, const int32_t len) override;
	void OnRelease(const uint64_t id) override;

private:
	Player& getPlayer(const uint64_t id);
	void onHello(const uint64_t id, const char* payload, const int32_t len);
	void onLoginReq(const uint64_t id, const char* payload, const int32_t len);
	void finishEntryOnDbThread(DbConn& conn, const uint64_t id, const std::string& packet);
	eLoginResult verifyEntryOnDbThread(const uint64_t id, const std::string& packet, std::string* outAccountID);
	eLoginResult loginAccountOnDbThread(DbConn& conn, const uint64_t id, const std::string& accountID);
	void onChatReq(const uint64_t id, const std::string& text);
	void sendGame(const uint64_t id, const eGameType type, const void* body, const size_t bodyLen);
	bool postExternal(DbThread::Job job);
	void banJobOnDbThread(DbConn& conn, const std::string& accountID, const int32_t minutes, const std::function<void(const AdminBanRes&)>& reply);
	void banOnDbThread(DbConn& conn, const std::string& accountID, const int32_t minutes, AdminBanRes* outRes);

	// 채팅방 하나 - 방 락 안에서 구성원 모두에게 보내 받는 사람마다 같은 순서(락 순서: 방 → 송신 → 라이브러리)
	// 들어가기는 finishEntryOnDbThread가 방 락 안에서 입장 응답을 넣으며 함께 한다
	void leaveRoom(const uint64_t id);

	void checkEntryDeadline();
	void disconnectBadPacket(const uint64_t id);

	std::vector<Player> mPlayers; // 같은 인덱스는 이전 세션의 OnRelease가 끝난 뒤에만 다시 쓰인다
	AccountTable mAccountTable;
	const GameRule mRule;
	GameDB* mGameDB;
	RedisClient* mRedis;
	mutable std::mutex mRoomLock;
	std::vector<uint64_t> mRoomMembers;
	std::atomic<bool> mbClosing = false;
	std::atomic<int32_t> mRecvInProgressCnt = 0; // Shutdown이 0이 되기를 기다린 뒤 DB 스레드를 멈춘다
	std::atomic<int64_t> mBadPacketCnt = 0;
	std::atomic<int64_t> mEntryTimeoutCnt = 0;
	std::atomic<int64_t> mIdleTimeoutCnt = 0;
	std::atomic<int64_t> mEntryAuthFailCnt = 0;
	std::atomic<int64_t> mEntryRejectCnt = 0;
	std::atomic<int64_t> mChatCnt = 0;
	IntervalThread mEntryWatch; // 워커 밖 스레드 - 라이브러리 Stop보다 먼저 멈춘다
};

std::ostream& operator<<(std::ostream& out, const GameServer& server);
