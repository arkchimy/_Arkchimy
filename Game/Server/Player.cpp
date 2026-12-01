#include "Player.h"
#include "Memory.h"
#include "SessionAuth.h"

void Player::Init(const uint64_t sessionID, const SOCKADDR_IN& remoteAddr)
{
	// 이전 세션 ID로 보내던 스레드가 이 칸의 새 세션 순번을 건드리지 않게
	std::lock_guard<std::mutex> lock(mSendLock);
	mSessionID = sessionID;
	mRemoteAddr = remoteAddr;
	mAcceptTick = GetTickCount64();
	mLastRecvTick = 0;
	mCipher.Clear();
	mHelloAccountNo = 0;
	mStartSeq = 0;
	mState = eEntryState::WaitHello;
}

uint64_t Player::GetEntryExpiredSessionID(const ULONGLONG limitMs)
{
	std::lock_guard<std::mutex> lock(mSendLock);
	const eEntryState state = mState;
	if (mSessionID == 0 || state == eEntryState::Entered || state == eEntryState::Pending)
	{
		return 0;
	}
	const ULONGLONG now = GetTickCount64(); // 접속 시각을 읽은 뒤에 now - 앞서면 부호 없는 뺄셈이 넘친다
	return (now - mAcceptTick > limitMs) ? mSessionID : 0;
}

void Player::TouchRecv()
{
	mLastRecvTick = GetTickCount64();
}

uint64_t Player::GetIdleExpiredSessionID(const ULONGLONG limitMs)
{
	std::lock_guard<std::mutex> lock(mSendLock);
	if (mSessionID == 0 || mState != eEntryState::Entered)
	{
		return 0;
	}
	// 시각을 먼저, now를 나중에 - 워커가 그사이 더 나중 시각을 써도 뺄셈이 넘치지 않게
	const ULONGLONG lastRecv = mLastRecvTick;
	const ULONGLONG now = GetTickCount64();
	return (now > lastRecv && now - lastRecv > limitMs) ? mSessionID : 0;
}

void Player::Clear()
{
	std::lock_guard<std::mutex> lock(mSendLock);
	mSessionID = 0;
	mRemoteAddr = SOCKADDR_IN{};
	mAccount = nullptr;
	mHelloAccountNo = 0;
	mStartSeq = 0;
	mLastRecvTick = 0;
	mCipher.Clear();
	mState = eEntryState::WaitHello;
}

void Player::SetAccount(Account* account)
{
	mAccount = account;
}

Account* Player::GetAccount() const
{
	return mAccount;
}

eEntryState Player::GetState() const
{
	return mState;
}

void Player::SetState(const eEntryState state)
{
	mState = state;
}

uint64_t Player::GetHelloAccountNo() const
{
	return mHelloAccountNo;
}

uint64_t Player::GetStartSeq() const
{
	return mStartSeq;
}

uint64_t Player::GetSessionID() const
{
	return mSessionID;
}

std::mutex& Player::GetSendLock()
{
	return mSendLock;
}

void Player::AcceptHelloLocked(const uint64_t accountNo, const uint64_t startSeq)
{
	mHelloAccountNo = accountNo;
	mStartSeq = startSeq;
	mState = eEntryState::WaitEnter;
}

bool Player::PrepareSendLocked(const uint64_t sessionID, const eGameType type, const void* body, const size_t bodyLen, std::string* outPacket)
{
	Assert(outPacket != nullptr, "PrepareSendLocked: outPacket이 null");
	if (mSessionID != sessionID || mState != eEntryState::Entered)
	{
		// 입장 전 세션에 보내는 코드가 생겨도 평문으로 새지 않게 버린다
		return false;
	}
	mCipher.SealPacket(type, body, bodyLen, outPacket);
	return true;
}

bool Player::BeginEntryLocked(const uint8_t (&sessionKey)[SESSION_KEY_LEN], const char* packet, const size_t packetLen)
{
	return OpenEnterRequest(sessionKey, mStartSeq, mHelloAccountNo, packet, packetLen, &mCipher);
}

void Player::CancelEntryLocked()
{
	mCipher.Clear();
}

void Player::OpenChannelLocked()
{
	Assert(mCipher.IsReady(), "OpenChannelLocked: BeginEntryLocked가 성공하기 전에 통로를 염");
	mLastRecvTick = GetTickCount64(); // 상태보다 먼저 - 감시가 Entered를 보면 입장 시각도 보이게
	mState = eEntryState::Entered;
}

bool Player::OpenReceived(const char* packet, const int32_t len, eGameType* outType, std::string* outBody)
{
	return mCipher.OpenPacket(packet, static_cast<size_t>(len), outType, outBody);
}
