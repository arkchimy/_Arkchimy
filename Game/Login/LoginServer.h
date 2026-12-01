#pragma once
#include <atomic>
#include <ostream>
#include <string>
#include <vector>
#include "NetworkLib.h" // 소켓 헤더를 먼저 - Windows.h가 먼저 들어오면 옛 winsock.h와 겹친다
#include "IntervalThread.h"
#include "LoginCrypto.h"
#include "LoginProtocol.h"
#include "LoginStorePool.h"
#include "PasswordHash.h"
#include "RsaKeyPool.h"

// 로그인 서버 - 비밀번호를 확인하고 세션 키를 Redis에 넣어 클라에게 준다. 모든 일을 워커가 한다
// 대가: 해시·DB·Redis를 기다리는 동안 그 워커는 다른 연결을 처리하지 못한다
class LoginServer final : public NetworkLib
{
public:
	// stores·signKey·keyPool은 서버보다 오래 살아야 한다
	LoginServer(const int32_t maxSession, LoginStorePool* stores, const PasswordHasher* hasher, const RsaKey* signKey, RsaKeyPool* keyPool,
		const int32_t idleLimitSec, const int32_t ackLimitSec);
	~LoginServer() override;

	void Shutdown();

	int64_t GetBadPacketCnt() const
	{
		return mBadPacketCnt;
	}
	int64_t GetRegisterCnt() const
	{
		return mRegisterCnt;
	}
	int64_t GetAuthOkCnt() const
	{
		return mAuthOkCnt;
	}
	int64_t GetAuthFailCnt() const
	{
		return mAuthFailCnt;
	}
	int32_t GetWorkingCnt() const
	{
		return mWorkingCnt;
	}
	int64_t GetIdleTimeoutCnt() const
	{
		return mIdleTimeoutCnt;
	}
	int64_t GetKeyEmptyCnt() const
	{
		return mKeyEmptyCnt;
	}
	int32_t GetKeyReadyCnt() const
	{
		return mKeyPool->GetReadyCnt();
	}
	int64_t GetKeyCreatedCnt() const
	{
		return mKeyPool->GetCreatedCnt();
	}
	int64_t GetKeyFailCnt() const
	{
		return mKeyPool->GetFailCnt();
	}
	int64_t GetAckCnt() const
	{
		return mAckCnt;
	}
	int64_t GetAckTimeoutCnt() const
	{
		return mAckTimeoutCnt;
	}
	int64_t GetFailWaitTimeoutCnt() const
	{
		return mFailWaitTimeoutCnt;
	}

protected:
	void OnAccept(const uint64_t id, const SOCKADDR_IN& remoteAddr) override;
	void OnRecv(const uint64_t id, const char* payload, const int32_t len) override;
	void OnRelease(const uint64_t id) override;

private:
	// 연결 상태 - 상태에 맞지 않는 메시지가 오면 잘못된 패킷으로 끊는다
	// WaitHello → Ready → Pending → Ready(가입, 서버 오류) / KeySent(로그인 성공) / FailSent(로그인 실패)
	// KeySent는 AuthAck를, FailSent는 클라가 끊기를 기다린다. loginAckSec 안에 끝나지 않으면 서버가 끊는다
	enum class eLoginState : uint8_t
	{
		WaitHello = 0,
		Ready = 1,
		Pending = 2,
		KeySent = 3,
		Closing = 4,
		FailSent = 5,
	};

	// 같은 세션의 콜백은 동시에 불리지 않아 워커가 락 없이 쓴다(감시가 읽는 값만 atomic)
	struct LoginSession
	{
		uint64_t SessionID = 0;
		std::atomic<eLoginState> State = eLoginState::WaitHello; // 바꿀 때는 LastActiveTick을 먼저 쓴다
		bool bRegistered = false;
		int32_t KeyUseCnt = 0;
		LoginChannel Channel;
		// 감시 스레드는 이 값을 읽는다(SessionID는 읽지 않는다). 0이면 빈 칸
		std::atomic<uint64_t> WatchSessionID = 0;
		std::atomic<ULONGLONG> LastActiveTick = 0;
	};

	LoginSession& getSession(const uint64_t id);
	void onHelloServer(const uint64_t id, const char* payload, const int32_t len);
	void onRecvPacket(const uint64_t id, const char* payload, const int32_t len);
	void sendSecure(const uint64_t id, const void* data, const int32_t len);
	void onRegisterReq(const uint64_t id, const char* payload, const int32_t len);
	void onAuthReq(const uint64_t id, const char* payload, const int32_t len);
	eRegisterResult registerAccount(LoginStore& store, const std::string& accountID, const std::string& password);
	AuthRes authenticate(LoginStore* store, const std::string& accountID, const std::string& password);
	void disconnectBadPacket(const uint64_t id);
	void onAuthAck(const uint64_t id, const int32_t len);
	void checkIdleDeadline();

	std::vector<LoginSession> mSessions;
	LoginStorePool* mStores;
	const PasswordHasher* mHasher;
	const RsaKey* mSignKey;
	RsaKeyPool* mKeyPool;
	std::atomic<int32_t> mWorkingCnt = 0;
	std::atomic<int64_t> mBadPacketCnt = 0;
	std::atomic<int64_t> mRegisterCnt = 0;
	std::atomic<int64_t> mAuthOkCnt = 0;
	std::atomic<int64_t> mAuthFailCnt = 0;
	std::atomic<int64_t> mIdleTimeoutCnt = 0;
	std::atomic<int64_t> mKeyEmptyCnt = 0;
	std::atomic<int64_t> mAckCnt = 0;
	std::atomic<int64_t> mAckTimeoutCnt = 0;
	std::atomic<int64_t> mFailWaitTimeoutCnt = 0;
	ULONGLONG mIdleLimitMs = 0;
	ULONGLONG mAckLimitMs = 0;
	IntervalThread mIdleWatch; // 라이브러리 Stop보다 먼저 멈춘다
};

std::ostream& operator<<(std::ostream& out, const LoginServer& server);
