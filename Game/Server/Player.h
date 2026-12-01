#pragma once
#include <WinSock2.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include "GameProtocol.h"
#include "SecureChannel.h"

class Account;

// 연결 상태 - 상태마다 받을 수 있는 것이 정해져 있고, 다른 것이 오면 끊는다
enum class eEntryState : uint8_t
{
	WaitHello = 0,
	WaitEnter = 1,
	Pending = 2,
	Entered = 3,
};

// 같은 세션의 콜백은 동시에 불리지 않는다. 다른 스레드가 만지는 것: 입장 처리(DB 스레드), 보내기(다른 세션의 워커·DB 스레드)
// 보내기는 송신 락 안에서 세션 ID 확인 → SeqNumber → 암호화 → 송신 링을 한 번에. 받기는 이 세션의 워커만
class Player final
{
public:
	void Init(const uint64_t sessionID, const SOCKADDR_IN& remoteAddr);
	void Clear();
	uint64_t GetSessionID() const;
	void SetAccount(Account* account);
	Account* GetAccount() const;
	eEntryState GetState() const;
	void SetState(const eEntryState state);
	uint64_t GetHelloAccountNo() const; // 워커가 적고 DB 스레드가 읽는다 - 대기열에 넣는 순서가 앞뒤를 정한다
	uint64_t GetStartSeq() const;

	std::mutex& GetSendLock();
	void AcceptHelloLocked(const uint64_t accountNo, const uint64_t startSeq);
	bool PrepareSendLocked(const uint64_t sessionID, const eGameType type, const void* body, const size_t bodyLen, std::string* outPacket);
	bool BeginEntryLocked(const uint8_t (&sessionKey)[SESSION_KEY_LEN], const char* packet, const size_t packetLen);
	void CancelEntryLocked();
	void OpenChannelLocked();
	bool OpenReceived(const char* packet, const int32_t len, eGameType* outType, std::string* outBody);
	uint64_t GetEntryExpiredSessionID(const ULONGLONG limitMs);
	void TouchRecv();
	uint64_t GetIdleExpiredSessionID(const ULONGLONG limitMs);

private:
	std::atomic<Account*> mAccount = nullptr; // 계정은 지워지지 않으므로 주소가 그대로다
	std::atomic<eEntryState> mState = eEntryState::WaitHello;
	uint64_t mHelloAccountNo = 0;
	uint64_t mStartSeq = 0;
	// 0이면 빈 칸 - 시퀀스 번호가 1부터라 한 칸이 2^32번 재사용되기 전까지 0이 나오지 않는다. 송신 락 안에서 바꾼다
	uint64_t mSessionID = 0;
	SOCKADDR_IN mRemoteAddr{};
	ULONGLONG mAcceptTick = 0;
	// 워커가 쓰고 감시 스레드가 읽는다(입장할 때는 송신 락 안에서 상태보다 먼저 쓴다)
	std::atomic<ULONGLONG> mLastRecvTick = 0;
	std::mutex mSendLock;
	ChannelCipher mCipher;
};
