#include <cstring>
#include <sodium.h>
#include "LoginServer.h"
#include "Memory.h"

// X'16진수' - 이스케이프 없이 어떤 바이트든 안전하다
static std::string toHexLiteral(const std::string& bytes)
{
	static const char HEX[] = "0123456789ABCDEF";
	std::string out = "X'";
	for (const char c : bytes)
	{
		const unsigned char byte = static_cast<unsigned char>(c);
		out += HEX[byte >> 4];
		out += HEX[byte & 0x0F];
	}
	out += "'";
	return out;
}

template <size_t N>
static bool readFixedString(const char (&field)[N], std::string* outValue)
{
	Assert(outValue != nullptr, "readFixedString: outValue가 null");
	const size_t len = strnlen(field, N);
	if (len == N)
	{
		return false;
	}
	outValue->assign(field, len);
	return true;
}

static bool isValidID(const std::string& accountID)
{
	return !accountID.empty() && accountID.size() < ACCOUNT_ID_LEN;
}

static bool isValidPassword(const std::string& password)
{
	return password.size() >= PASSWORD_MIN_LEN && password.size() <= PASSWORD_MAX_LEN;
}

static void wipe(std::string* outValue) // 짧은 문자열은 객체 안 버퍼에 있어 소멸만으로는 남는다
{
	Assert(outValue != nullptr, "wipe: outValue가 null");
	sodium_memzero(outValue->data(), outValue->size());
}

class WorkingScope final
{
public:
	explicit WorkingScope(std::atomic<int32_t>* counter)
		: mCounter(counter)
	{
		Assert(counter != nullptr, "WorkingScope: counter가 null");
		++(*mCounter);
	}
	~WorkingScope()
	{
		--(*mCounter);
	}
	WorkingScope(const WorkingScope&) = delete;
	WorkingScope& operator=(const WorkingScope&) = delete;

private:
	std::atomic<int32_t>* mCounter;
};

LoginServer::LoginServer(const int32_t maxSession, LoginStorePool* stores, const PasswordHasher* hasher, const RsaKey* signKey, RsaKeyPool* keyPool,
	const int32_t idleLimitSec, const int32_t ackLimitSec)
	: mSessions(maxSession)
	, mStores(stores)
	, mHasher(hasher)
	, mSignKey(signKey)
	, mKeyPool(keyPool)
	, mIdleLimitMs(static_cast<ULONGLONG>(idleLimitSec) * 1000)
	, mAckLimitMs(static_cast<ULONGLONG>(ackLimitSec) * 1000)
{
	Assert(stores != nullptr && hasher != nullptr && signKey != nullptr && signKey->IsReady() && keyPool != nullptr,
		"LoginServer: DB·Redis 연결·해시·서버 고정 키·키 쌍 풀이 없음");
	Assert(ackLimitSec > 0, "LoginServer: ackLimitSec가 0 이하 - 확인 기한은 끌 수 없다");
	mIdleWatch.Start(1000, std::bind(&LoginServer::checkIdleDeadline, this));
}

LoginServer::~LoginServer()
{
	Shutdown(); // 파생 소멸자에서 멈춘다 - 기반 소멸자 시점엔 OnRelease가 순수 가상 호출이 된다
}

void LoginServer::Shutdown()
{
	mIdleWatch.Stop(); // 워커 밖 스레드는 라이브러리 Stop 전에 멈춘다
	mKeyPool->StopRefill(); // 종료 중 OnRelease가 아무도 쓰지 않을 새 키를 만들지 않게
	Stop();
}

LoginServer::LoginSession& LoginServer::getSession(const uint64_t id)
{
	const uint32_t index = static_cast<uint32_t>(id);
	Assert(index < mSessions.size(), "getSession: 인덱스 범위 밖 - 생성자의 maxSession과 Start의 MaxSession이 다름");
	return mSessions[index];
}

void LoginServer::OnAccept(const uint64_t id, const SOCKADDR_IN&)
{
	LoginSession& session = getSession(id);
	Assert(session.SessionID == 0, "OnAccept: 이전 세션이 정리되지 않음");
	session.SessionID = id;
	session.bRegistered = false;
	session.Channel.Clear();
	// 시각을 먼저, ID를 나중에 - 감시가 새 ID를 보면 새 시각도 보인다
	session.LastActiveTick = GetTickCount64();
	session.State = eLoginState::WaitHello;
	session.WatchSessionID = id;
}

void LoginServer::OnRelease(const uint64_t id)
{
	LoginSession& session = getSession(id);
	Assert(session.SessionID == id, "OnRelease: 다른 세션");
	session.WatchSessionID = 0;
	session.SessionID = 0;
	// 마지막 콜백 - 키는 풀에 돌려준다(다 쓴 키는 이 워커가 새로 만든다)
	if (session.KeyUseCnt > 0)
	{
		mKeyPool->Return(session.Channel.ReleaseMine(), session.KeyUseCnt);
		session.KeyUseCnt = 0;
	}
	session.Channel.Clear();
}

void LoginServer::OnRecv(const uint64_t id, const char* payload, const int32_t len)
{
	LoginSession& session = getSession(id);
	if (session.State == eLoginState::WaitHello)
	{
		onHelloServer(id, payload, len);
	}
	else
	{
		// 같은 세션의 OnRecv는 동시에 불리지 않아 받는 번호에 락이 없다
		std::string plain;
		if (session.Channel.Open(payload, static_cast<size_t>(len), &plain))
		{
			onRecvPacket(id, plain.data(), static_cast<int32_t>(plain.size()));
		}
		else
		{
			disconnectBadPacket(id);
		}
		wipe(&plain);
	}
}

void LoginServer::onHelloServer(const uint64_t id, const char* payload, const int32_t len)
{
	HelloServer hello;
	if (len != static_cast<int32_t>(sizeof(HelloServer)))
	{
		disconnectBadPacket(id);
		return;
	}
	MemCpy(&hello, payload, sizeof(hello));
	if (hello.Type != eLoginType::HelloServer)
	{
		disconnectBadPacket(id);
		return;
	}
	LoginSession& session = getSession(id);
	if (session.KeyUseCnt > 0)
	{
		// 키를 이미 빌린 세션의 두 번째 HelloServer - 받으면 빌린 키를 반납 없이 지우므로 끊는다
		disconnectBadPacket(id);
		return;
	}
	UniquePtr<RsaKey> serverKey = mKeyPool->Take(&session.KeyUseCnt);
	if (serverKey == nullptr)
	{
		++mKeyEmptyCnt; // 풀의 키를 모두 빌려 갔다 - 잠가 보낼 통로가 없어 응답 없이 끊는다
		Disconnect(id);
		return;
	}
	HelloClient reply{};
	if (!session.Channel.AcceptClient(hello, mSignKey, std::move(serverKey), &reply))
	{
		disconnectBadPacket(id);
		return;
	}
	session.LastActiveTick = GetTickCount64(); // 상태보다 시각을 먼저 - 요청 기한은 HelloClient를 보낸 때부터
	session.State = eLoginState::Ready;
	SendPacket(id, reinterpret_cast<const char*>(&reply), sizeof(reply));
}

void LoginServer::sendSecure(const uint64_t id, const void* data, const int32_t len)
{
	LoginSession& session = getSession(id);
	std::string packet;
	// 보내는 스레드는 이 세션의 워커뿐이라 번호·잠그기·송신에 락이 없다
	if (!session.Channel.Seal(data, static_cast<size_t>(len), &packet))
	{
		Disconnect(id);
		return;
	}
	SendPacket(id, packet.data(), static_cast<int32_t>(packet.size()));
	session.LastActiveTick = GetTickCount64();
}

void LoginServer::onRecvPacket(const uint64_t id, const char* payload, const int32_t len)
{
	if (len < static_cast<int32_t>(sizeof(eLoginType)))
	{
		disconnectBadPacket(id);
		return;
	}
	eLoginType type;
	MemCpy(&type, payload, sizeof(type));
	const eLoginState state = getSession(id).State;
	if (state == eLoginState::Ready && type == eLoginType::RegisterReq)
	{
		onRegisterReq(id, payload, len);
	}
	else if (state == eLoginState::Ready && type == eLoginType::AuthReq)
	{
		onAuthReq(id, payload, len);
	}
	else if (state == eLoginState::KeySent && type == eLoginType::AuthAck)
	{
		onAuthAck(id, len);
	}
	else
	{
		disconnectBadPacket(id);
	}
}

void LoginServer::onAuthAck(const uint64_t id, const int32_t len)
{
	if (len != static_cast<int32_t>(sizeof(AuthAck)))
	{
		disconnectBadPacket(id);
		return;
	}
	// 클라가 이미 응답을 읽었으므로 RST로 닫아도 잃을 것이 없다
	getSession(id).State = eLoginState::Closing;
	++mAckCnt;
	Disconnect(id);
}

void LoginServer::onRegisterReq(const uint64_t id, const char* payload, const int32_t len)
{
	if (len != static_cast<int32_t>(sizeof(RegisterReq)))
	{
		disconnectBadPacket(id);
		return;
	}
	RegisterReq req;
	MemCpy(&req, payload, sizeof(req));
	std::string accountID;
	std::string password;
	RegisterRes res{ eLoginType::RegisterRes, eRegisterResult::Ok };
	if (!readFixedString(req.AccountID, &accountID) || !isValidID(accountID))
	{
		res.Result = eRegisterResult::BadID;
	}
	else if (!readFixedString(req.Password, &password) || !isValidPassword(password))
	{
		res.Result = eRegisterResult::BadPassword;
	}
	sodium_memzero(req.Password, sizeof(req.Password));
	LoginSession& session = getSession(id);
	if (session.bRegistered)
	{
		wipe(&password);
		disconnectBadPacket(id); // 한 연결에서 가입은 한 번 - 해시·INSERT를 계속 시키지 못하게
		return;
	}
	if (res.Result == eRegisterResult::Ok)
	{
		// 상태보다 시각을 먼저 - 감시가 Ready를 읽은 직후 Pending이 돼도 옛 시각으로 끊지 않게
		session.LastActiveTick = GetTickCount64();
		session.State = eLoginState::Pending;
		const WorkingScope working(&mWorkingCnt);
		const StoreLease lease(mStores);
		res.Result = (lease.Get() != nullptr) ? registerAccount(*lease.Get(), accountID, password) : eRegisterResult::ServerError;
		session.bRegistered = (res.Result == eRegisterResult::Ok);
	}
	wipe(&password);
	session.LastActiveTick = GetTickCount64();
	session.State = eLoginState::Ready;
	sendSecure(id, &res, sizeof(res));
}

void LoginServer::onAuthReq(const uint64_t id, const char* payload, const int32_t len)
{
	if (len != static_cast<int32_t>(sizeof(AuthReq)))
	{
		disconnectBadPacket(id);
		return;
	}
	AuthReq req;
	MemCpy(&req, payload, sizeof(req));
	std::string accountID;
	std::string password;
	const bool bWellFormed = readFixedString(req.AccountID, &accountID) && readFixedString(req.Password, &password);
	sodium_memzero(req.Password, sizeof(req.Password));
	if (!bWellFormed)
	{
		wipe(&password);
		disconnectBadPacket(id);
		return;
	}
	LoginSession& session = getSession(id);
	// 상태보다 시각을 먼저 - 감시가 Ready를 읽은 직후 Pending이 돼도 옛 시각으로 끊지 않게
	session.LastActiveTick = GetTickCount64();
	session.State = eLoginState::Pending;
	const WorkingScope working(&mWorkingCnt);
	const StoreLease lease(mStores);
	// 대입이 아니라 초기화 - 세션 키 사본을 남기지 않는다
	AuthRes result = authenticate(lease.Get(), accountID, password);
	wipe(&password);
	session.LastActiveTick = GetTickCount64();
	// 실패한 연결은 다음 요청을 받지 않는다 - 비밀번호는 한 연결에 한 번
	// 실패 응답 뒤 바로 끊지 않는다 - 클라가 읽기 전에 RST가 닿으면 응답이 사라진다. 클라가 안 끊으면 확인 기한으로 끊는다
	eLoginState next = eLoginState::Ready;
	if (result.Result == eAuthResult::Ok)
	{
		next = eLoginState::KeySent;
	}
	else if (result.Result == eAuthResult::Fail)
	{
		next = eLoginState::FailSent;
	}
	session.State = next;
	sendSecure(id, &result, sizeof(result));
	sodium_memzero(result.SessionKey, sizeof(result.SessionKey));
}

eRegisterResult LoginServer::registerAccount(LoginStore& store, const std::string& accountID, const std::string& password)
{
	DbConn& conn = store.Db;
	const std::string idLiteral = toHexLiteral(accountID);
	std::vector<std::vector<std::string>> rows;
	if (!conn.Query("SELECT 1 FROM credentials WHERE account_id = " + idLiteral, &rows))
	{
		return eRegisterResult::ServerError;
	}
	if (!rows.empty())
	{
		return eRegisterResult::Exists;
	}
	std::string hash;
	if (!mHasher->Hash(password, &hash))
	{
		return eRegisterResult::ServerError;
	}
	// 해시 문자열은 $·,·=·+·/와 영숫자뿐이라 따옴표 안에 그대로 넣어도 된다
	const bool bInserted = conn.Exec("INSERT INTO credentials (account_id, password_hash) VALUES (" + idLiteral + ", '" + hash + "')", "credentials INSERT");
	if (!bInserted)
	{
		// 같은 아이디가 동시에 가입하면 UNIQUE에 걸린다 - 다시 읽어 있으면 Exists
		const bool bQueried = conn.Query("SELECT 1 FROM credentials WHERE account_id = " + idLiteral, &rows);
		return (bQueried && !rows.empty()) ? eRegisterResult::Exists : eRegisterResult::ServerError;
	}
	++mRegisterCnt;
	return eRegisterResult::Ok;
}

AuthRes LoginServer::authenticate(LoginStore* store, const std::string& accountID, const std::string& password)
{
	AuthRes res{};
	res.Type = eLoginType::AuthRes;
	res.Result = eAuthResult::Fail;
	std::vector<std::vector<std::string>> rows;
	std::string hash;
	uint64_t accountNo = 0;
	if (store == nullptr)
	{
		res.Result = eAuthResult::ServerError;
	}
	// 없는 아이디도 해시 한 번만큼 걸리게 - 응답 시간으로 비밀번호 맞혀 보기를 돕지 않게
	else if (!isValidID(accountID) || !isValidPassword(password))
	{
		mHasher->VerifyDummy(password);
	}
	else if (!store->Db.Query("SELECT account_no, password_hash FROM credentials WHERE account_id = " + toHexLiteral(accountID), &rows))
	{
		res.Result = eAuthResult::ServerError;
	}
	else if (rows.empty() || rows[0].size() < 2)
	{
		mHasher->VerifyDummy(password);
	}
	else if (mHasher->Verify(password, rows[0][1]))
	{
		accountNo = _strtoui64(rows[0][0].c_str(), nullptr, 10);
		hash = rows[0][1];
		res.Result = eAuthResult::Ok;
	}

	if (res.Result == eAuthResult::Ok && mHasher->NeedsRehash(hash))
	{
		std::string newHash;
		if (mHasher->Hash(password, &newHash))
		{
			store->Db.Exec("UPDATE credentials SET password_hash = '" + newHash + "' WHERE account_no = " + std::to_string(accountNo), "credentials 해시 바꾸기");
		}
	}
	if (res.Result == eAuthResult::Ok)
	{
		randombytes_buf(res.SessionKey, sizeof(res.SessionKey));
		std::string value;
		// 처음부터 다 들어갈 크기로 - 커지며 옮겨 간 옛 버퍼에 세션 키가 남지 않게
		value.reserve(sizeof(res.SessionKey) + accountID.size());
		value.append(reinterpret_cast<const char*>(res.SessionKey), sizeof(res.SessionKey));
		value += accountID;
		const bool bStored = store->Redis.SetEx("session:" + std::to_string(accountNo), value, SESSION_KEY_TTL_SEC);
		wipe(&value);
		if (bStored)
		{
			res.AccountNo = accountNo;
		}
		else
		{
			sodium_memzero(res.SessionKey, sizeof(res.SessionKey));
			res.Result = eAuthResult::ServerError;
		}
	}
	if (res.Result == eAuthResult::Ok)
	{
		++mAuthOkCnt;
	}
	else if (res.Result == eAuthResult::Fail)
	{
		++mAuthFailCnt;
	}
	return res;
}

void LoginServer::disconnectBadPacket(const uint64_t id)
{
	++mBadPacketCnt;
	Disconnect(id);
}

void LoginServer::checkIdleDeadline()
{
	std::vector<uint64_t> idleExpired;
	std::vector<uint64_t> ackExpired;
	std::vector<uint64_t> failWaitExpired;
	for (LoginSession& session : mSessions)
	{
		const uint64_t sessionID = session.WatchSessionID;
		if (sessionID == 0)
		{
			continue;
		}
		// 상태를 먼저, 시각을 나중에 읽는다 - 쓰는 쪽은 시각을 먼저 쓴다
		const eLoginState state = session.State;
		const bool bAckWait = (state == eLoginState::KeySent || state == eLoginState::FailSent);
		const bool bIdleWait = (mIdleLimitMs > 0) && (state == eLoginState::WaitHello || state == eLoginState::Ready);
		if (!bAckWait && !bIdleWait)
		{
			continue;
		}
		const ULONGLONG lastActive = session.LastActiveTick;
		const ULONGLONG now = GetTickCount64(); // 시각을 읽은 뒤에 now - 앞서면 부호 없는 뺄셈이 넘친다
		if (bAckWait && now - lastActive > mAckLimitMs)
		{
			if (state == eLoginState::KeySent)
			{
				ackExpired.push_back(sessionID);
			}
			else
			{
				failWaitExpired.push_back(sessionID);
			}
		}
		else if (bIdleWait && now - lastActive > mIdleLimitMs)
		{
			idleExpired.push_back(sessionID);
		}
	}
	for (const uint64_t sessionID : idleExpired)
	{
		Disconnect(sessionID);
		++mIdleTimeoutCnt;
	}
	for (const uint64_t sessionID : ackExpired)
	{
		Disconnect(sessionID);
		++mAckTimeoutCnt;
	}
	for (const uint64_t sessionID : failWaitExpired)
	{
		Disconnect(sessionID);
		++mFailWaitTimeoutCnt;
	}
}

std::ostream& operator<<(std::ostream& out, const LoginServer& server)
{
	const NetStat stat = server.GetStat();
	out << "[stat] 세션=" << server.GetSessionCnt()
		<< " 수락=" << server.GetAcceptCnt()
		<< " 해제=" << server.GetReleaseCnt()
		<< " 비정상헤더=" << stat.BadPacketCnt
		<< " 잘못된패킷=" << server.GetBadPacketCnt()
		<< " 가입=" << server.GetRegisterCnt()
		<< " 로그인성공=" << server.GetAuthOkCnt()
		<< " 로그인실패=" << server.GetAuthFailCnt()
		<< " 처리중워커=" << server.GetWorkingCnt()
		<< " 기한끊김=" << server.GetIdleTimeoutCnt()
		<< " 키쌍=" << server.GetKeyReadyCnt()
		<< " 키쌍부족끊김=" << server.GetKeyEmptyCnt()
		<< " 키생성=" << server.GetKeyCreatedCnt()
		<< " 키생성실패=" << server.GetKeyFailCnt()
		<< " 확인받음=" << server.GetAckCnt()
		// 이름에 기한끊김을 넣지 않는다 - 시험이 이름 일부로 찾는다
		<< " 확인시간초과=" << server.GetAckTimeoutCnt()
		<< " 실패뒤시간초과=" << server.GetFailWaitTimeoutCnt();
	return out;
}
