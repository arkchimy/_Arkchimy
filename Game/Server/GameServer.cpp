#include <ctime>
#include "GameServer.h"
#include "DbThread.h"
#include "LoginProtocol.h"
#include "SecureChannel.h"
#include "SessionAuth.h"

enum : int64_t
{
	LOGIN_DB_QUEUE_MAX = 500,
};
// 입장 실패는 어떤 이유든 응답 없이 끊는다 - 키가 없거나 틀린 연결에 보낼 것이 없다

GameServer::GameServer(const int32_t maxSession, const GameRule& rule, GameDB* gameDB, RedisClient* redis)
	: mPlayers(maxSession)
	, mRule(rule)
	, mGameDB(gameDB)
	, mRedis(redis)
{
	Assert(gameDB != nullptr && redis != nullptr, "GameServer: gameDB·redis가 null");
	mRoomMembers.reserve(static_cast<size_t>(maxSession));
	if (rule.EntryLimitSec > 0 || rule.IdleLimitSec > 0)
	{
		mEntryWatch.Start(1000, std::bind(&GameServer::checkEntryDeadline, this));
	}
}

void GameServer::checkEntryDeadline()
{
	// 입장 전에는 입장 기한, 입장 뒤에는 유휴 기한(하트비트) - 빈 연결과 사라진 클라를 정리한다
	// 칸마다 송신 락으로 잠깐 보고, 끊기는 락 밖에서
	const ULONGLONG entryLimitMs = static_cast<ULONGLONG>(mRule.EntryLimitSec) * 1000;
	const ULONGLONG idleLimitMs = static_cast<ULONGLONG>(mRule.IdleLimitSec) * 1000;
	std::vector<uint64_t> entryExpired;
	std::vector<uint64_t> idleExpired;
	for (Player& player : mPlayers)
	{
		const uint64_t entrySessionID = (entryLimitMs > 0) ? player.GetEntryExpiredSessionID(entryLimitMs) : 0;
		if (entrySessionID != 0)
		{
			entryExpired.push_back(entrySessionID);
			continue;
		}
		const uint64_t idleSessionID = (idleLimitMs > 0) ? player.GetIdleExpiredSessionID(idleLimitMs) : 0;
		if (idleSessionID != 0)
		{
			idleExpired.push_back(idleSessionID);
		}
	}
	for (const uint64_t sessionID : entryExpired)
	{
		Disconnect(sessionID);
		++mEntryTimeoutCnt;
	}
	for (const uint64_t sessionID : idleExpired)
	{
		Disconnect(sessionID);
		++mIdleTimeoutCnt;
	}
}

GameServer::~GameServer()
{
	Shutdown(); // 파생 소멸자에서 멈춘다 - 기반 소멸자 시점엔 OnRelease가 순수 가상 호출이 된다
}

void GameServer::Shutdown()
{
	mEntryWatch.Stop(); // 워커 밖 스레드는 라이브러리 Stop 전에 멈춘다
	mbClosing = true;
	while (mRecvInProgressCnt != 0)
	{
		Sleep(1); // 처리 중이던 패킷이 넣는 DB 요청까지 받은 뒤에 DB 스레드를 멈춘다
	}
	mGameDB->GetThread().Stop();
	Stop();
}

void GameServer::OnAccept(const uint64_t id, const SOCKADDR_IN& remoteAddr)
{
	Player& player = getPlayer(id);
	Assert(player.GetSessionID() == 0, "OnAccept: 이전 세션의 Player가 정리되지 않음");
	player.Init(id, remoteAddr);
}

void GameServer::sendGame(const uint64_t id, const eGameType type, const void* body, const size_t bodyLen)
{
	// 워커·DB 스레드가 한 세션에 동시에 보낼 수 있어 SeqNumber·암호화·송신 링 넣기를 송신 락 안에서 한 번에
	// 락 순서: 방 락 → 송신 락 → 라이브러리 세션 락
	Player& player = getPlayer(id);
	std::string packet;
	std::lock_guard<std::mutex> lock(player.GetSendLock());
	if (player.PrepareSendLocked(id, type, body, bodyLen, &packet))
	{
		SendPacket(id, packet.data(), static_cast<int32_t>(packet.size()));
	}
}

void GameServer::OnRecv(const uint64_t id, const char* payload, const int32_t len)
{
	// 처리 중 수를 먼저 올리고 종료 표시를 본다 - Shutdown과 둘 중 하나는 반드시 상대를 본다
	++mRecvInProgressCnt;
	if (!mbClosing)
	{
		Player& player = getPlayer(id);
		switch (player.GetState())
		{
		case eEntryState::WaitHello:
			onHello(id, payload, len);
			break;
		case eEntryState::WaitEnter:
			onLoginReq(id, payload, len);
			break;
		case eEntryState::Entered:
		{
			// 같은 세션의 OnRecv는 동시에 불리지 않아 받는 SeqNumber는 락이 없다
			eGameType type = eGameType::Hello;
			std::string body;
			if (!player.OpenReceived(payload, len, &type, &body))
			{
				disconnectBadPacket(id);
			}
			else if (type == eGameType::ChatReq)
			{
				player.TouchRecv();
				onChatReq(id, body);
			}
			else if (type == eGameType::Heartbeat && body.empty())
			{
				player.TouchRecv();
			}
			else
			{
				disconnectBadPacket(id);
			}
			break;
		}
		case eEntryState::Pending:
		default:
			disconnectBadPacket(id);
			break;
		}
	}
	--mRecvInProgressCnt;
}

void GameServer::OnRelease(const uint64_t id)
{
	Player& player = getPlayer(id);
	Assert(player.GetSessionID() == id, "OnRelease: 다른 세션의 Player");
	leaveRoom(id);
	const Account* account = player.GetAccount();
	if (account != nullptr)
	{
		mAccountTable.Logout(account->GetID(), id);
	}
	player.Clear();
}

void GameServer::onHello(const uint64_t id, const char* payload, const int32_t len)
{
	Hello hello{};
	if (len == static_cast<int32_t>(sizeof(Hello)))
	{
		MemCpy(&hello, payload, sizeof(hello));
	}
	if (hello.Type != eGameType::Hello)
	{
		disconnectBadPacket(id);
		return;
	}
	// Redis는 보지 않는다 - Hello만으로 DB 스레드 일이 생기지 않게. 받은 것보다 많이 보내지 않는다
	const Challenge challenge{ eGameType::Challenge, MakeStartSeq() };
	Player& player = getPlayer(id);
	std::lock_guard<std::mutex> lock(player.GetSendLock());
	player.AcceptHelloLocked(hello.AccountNo, challenge.StartSeq);
	SendPacket(id, reinterpret_cast<const char*>(&challenge), sizeof(challenge));
}

void GameServer::onLoginReq(const uint64_t id, const char* payload, const int32_t len)
{
	Player& player = getPlayer(id);
	PacketHead head{};
	if (len == LOGIN_REQ_PACKET_LEN)
	{
		MemCpy(&head, payload, sizeof(head));
	}
	if (head.Type != eGameType::LoginReq)
	{
		disconnectBadPacket(id);
		return;
	}
	if (head.Seq != player.GetStartSeq())
	{
		++mEntryAuthFailCnt; // 다른 연결에서 가로챈 입장 요청 - 풀지 않고 Redis 키도 건드리지 않는다
		Disconnect(id);
		return;
	}
	// 인증 전에 받는 패킷이라 DB 대기열이 한없이 길어질 수 있다 - 많이 밀렸으면 바로 거절
	if (mGameDB->GetThread().GetPendingCnt() >= LOGIN_DB_QUEUE_MAX)
	{
		++mEntryRejectCnt;
		Disconnect(id);
		return;
	}
	// Redis·MySQL은 블록되므로 DB 스레드에 넘긴다. 결과를 보낼 때까지 세션이 해제되지 않게 붙잡는다
	if (!HoldSession(id))
	{
		return;
	}
	player.SetState(eEntryState::Pending);
	mGameDB->GetThread().Post(std::bind(&GameServer::finishEntryOnDbThread, this, std::placeholders::_1, id, std::string(payload, static_cast<size_t>(len))));
}

void GameServer::finishEntryOnDbThread(DbConn& conn, const uint64_t id, const std::string& packet)
{
	std::string accountID;
	eLoginResult result = verifyEntryOnDbThread(id, packet, &accountID);
	if (result == eLoginResult::Ok)
	{
		result = loginAccountOnDbThread(conn, id, accountID);
	}
	Player& player = getPlayer(id);
	if (result == eLoginResult::Ok)
	{
		// 방 락 안에서 응답을 넣고 방에 들어간다 - 응답을 받자마자 보낸 첫 채팅도 방에 들어간 뒤 방송된다
		std::lock_guard<std::mutex> roomLock(mRoomLock);
		{
			// 상태를 먼저 입장으로 바꾸고 응답을 보낸다 - 거꾸로면 응답 직후 온 첫 메시지를 입장 처리 중으로 보고 끊는다
			std::lock_guard<std::mutex> lock(player.GetSendLock());
			player.OpenChannelLocked();
			const LoginResBody res{ eLoginResult::Ok };
			std::string out;
			if (player.PrepareSendLocked(id, eGameType::LoginRes, &res, sizeof(res), &out))
			{
				SendPacket(id, out.data(), static_cast<int32_t>(out.size()));
			}
		}
		mRoomMembers.push_back(id);
	}
	else
	{
		{
			std::lock_guard<std::mutex> lock(player.GetSendLock());
			player.CancelEntryLocked();
		}
		Disconnect(id);
		if (result == eLoginResult::AuthFail)
		{
			++mEntryAuthFailCnt;
		}
		else
		{
			++mEntryRejectCnt;
		}
	}
	UnholdSession(id);
}

eLoginResult GameServer::verifyEntryOnDbThread(const uint64_t id, const std::string& packet, std::string* outAccountID)
{
	Assert(outAccountID != nullptr, "verifyEntryOnDbThread: outAccountID가 null");
	Player& player = getPlayer(id);
	const std::string key = "session:" + std::to_string(player.GetHelloAccountNo());
	std::string value;
	bool bFound = false;
	if (!mRedis->Get(key, &value, &bFound))
	{
		return eLoginResult::DbError;
	}
	if (!bFound || value.size() <= SESSION_KEY_LEN || value.size() >= SESSION_KEY_LEN + ACCOUNT_ID_LEN)
	{
		return eLoginResult::AuthFail;
	}
	eLoginResult result = eLoginResult::AuthFail;
	uint8_t sessionKey[SESSION_KEY_LEN];
	MemCpy(sessionKey, value.data(), sizeof(sessionKey));
	bool bOpened = false;
	{
		std::lock_guard<std::mutex> lock(player.GetSendLock());
		bOpened = player.BeginEntryLocked(sessionKey, packet.data(), packet.size());
	}
	if (bOpened) // 틀리면 지우지 않는다 - 키를 모르는 가짜 요청으로 남의 키를 지워 진짜 사용자를 막지 못하게
	{
		// 읽은 값과 같을 때만 지운다 - 그사이 같은 계정이 새 키로 덮어썼으면 새 키는 남는다
		int64_t removedCnt = 0;
		if (!mRedis->DelIfEquals(key, value, &removedCnt))
		{
			result = eLoginResult::DbError;
		}
		else if (removedCnt == 1)
		{
			result = eLoginResult::Ok;
			*outAccountID = value.substr(SESSION_KEY_LEN);
		}
	}
	SecureZeroMemory(sessionKey, sizeof(sessionKey));
	SecureZeroMemory(value.data(), value.size());
	return result;
}

eLoginResult GameServer::loginAccountOnDbThread(DbConn& conn, const uint64_t id, const std::string& accountID)
{
	UniquePtr<Account> loaded;
	if (!mAccountTable.Has(accountID))
	{
		loaded = GameDB::LoadOrCreate(conn, accountID);
		if (loaded == nullptr)
		{
			return eLoginResult::DbError;
		}
	}
	Account* account = nullptr;
	uint64_t replacedSessionID = 0;
	const eLoginResult result = mAccountTable.Login(accountID, id, std::move(loaded), &account, &replacedSessionID);
	if (result == eLoginResult::Ok)
	{
		getPlayer(id).SetAccount(account);
		if (replacedSessionID != 0)
		{
			// 같은 계정이 이미 입장해 있었다 - 기존 연결을 끊고 새 연결이 입장한다(끊긴 줄 모르는 이전 접속도 정리된다)
			Disconnect(replacedSessionID);
		}
	}
	return result;
}

void GameServer::leaveRoom(const uint64_t id)
{
	std::lock_guard<std::mutex> lock(mRoomLock);
	for (size_t i = 0; i < mRoomMembers.size(); ++i)
	{
		if (mRoomMembers[i] == id)
		{
			mRoomMembers[i] = mRoomMembers.back();
			mRoomMembers.pop_back();
			return;
		}
	}
}

void GameServer::onChatReq(const uint64_t id, const std::string& text)
{
	if (text.empty() || text.size() > CHAT_TEXT_MAX)
	{
		disconnectBadPacket(id);
		return;
	}
	ChatNotifyBody notify{};
	const std::string& senderID = getPlayer(id).GetAccount()->GetID();
	MemCpy(notify.SenderID, senderID.data(), senderID.size());
	MemCpy(notify.Text, text.data(), text.size());
	const size_t notifyLen = offsetof(ChatNotifyBody, Text) + text.size();

	// 방 락 안에서 구성원 모두에게 - 워커 둘이 동시에 방송해도 받는 사람마다 같은 순서
	std::lock_guard<std::mutex> lock(mRoomLock);
	for (const uint64_t memberID : mRoomMembers)
	{
		sendGame(memberID, eGameType::ChatNotify, &notify, notifyLen);
	}
	++mChatCnt;
}
Player& GameServer::getPlayer(const uint64_t id)
{
	const uint32_t index = static_cast<uint32_t>(id);
	Assert(index < mPlayers.size(), "getPlayer: 인덱스 범위 밖 - 생성자의 maxSession과 Start의 MaxSession이 다름");
	return mPlayers[index];
}

void GameServer::disconnectBadPacket(const uint64_t id)
{
	++mBadPacketCnt;
	Disconnect(id);
}

bool GameServer::postExternal(DbThread::Job job)
{
	++mRecvInProgressCnt;
	const bool bAccepted = !mbClosing;
	if (bAccepted)
	{
		mGameDB->GetThread().Post(std::move(job));
	}
	--mRecvInProgressCnt;
	return bAccepted;
}

void GameServer::AdminBan(const std::string& accountID, const int32_t minutes, const std::function<void(const AdminBanRes&)>& reply)
{
	if (!postExternal(std::bind(&GameServer::banJobOnDbThread, this, std::placeholders::_1, accountID, minutes, reply)))
	{
		AdminBanRes res{};
		res.Type = eAdminType::BanRes;
		res.Result = eBanResult::DbError;
		reply(res);
	}
}

void GameServer::banJobOnDbThread(DbConn& conn, const std::string& accountID, const int32_t minutes, const std::function<void(const AdminBanRes&)>& reply)
{
	AdminBanRes res{};
	res.Type = eAdminType::BanRes;
	banOnDbThread(conn, accountID, minutes, &res);
	reply(res);
}

void GameServer::banOnDbThread(DbConn& conn, const std::string& accountID, const int32_t minutes, AdminBanRes* outRes)
{
	Assert(outRes != nullptr, "banOnDbThread: outRes가 null");
	if (minutes < 0 || minutes > ADMIN_BAN_MINUTES_MAX)
	{
		outRes->Result = eBanResult::BadValue;
		return;
	}
	const int64_t banUntil = (minutes > 0) ? static_cast<int64_t>(time(nullptr)) + static_cast<int64_t>(minutes) * 60 : 0;
	Account* const account = mAccountTable.Find(accountID);
	if (account != nullptr)
	{
		// 입장은 메모리의 차단 값을 보므로 메모리를 먼저, 저장은 같은 계정 락 안에서
		std::lock_guard<std::mutex> accountLock(account->GetLock());
		account->SetBanUntil(banUntil);
		mGameDB->SaveBan(accountID, banUntil);
		outRes->Result = eBanResult::Ok;
	}
	else
	{
		// DB에만 있는 계정 - 이 스레드에서 바로 써야 뒤에 줄 선 그 계정의 입장이 차단 값을 읽는다
		std::vector<std::vector<std::string>> rows;
		if (!conn.Query("SELECT 1 FROM accounts WHERE account_id = " + GameDB::ToHexLiteral(accountID), &rows))
		{
			outRes->Result = eBanResult::DbError;
		}
		else if (rows.empty())
		{
			outRes->Result = eBanResult::NotFound;
		}
		else
		{
			outRes->Result = DbThread::RunTransaction(conn, { GameDB::MakeBanSQL(accountID, banUntil) }, "제재(DB만)") ? eBanResult::Ok : eBanResult::DbError;
		}
	}
	if (outRes->Result == eBanResult::Ok && banUntil > 0)
	{
		const uint64_t onlineSessionID = mAccountTable.GetOnlineSessionID(accountID);
		if (onlineSessionID != 0)
		{
			Disconnect(onlineSessionID);
			outRes->bKicked = 1;
		}
	}
}

int64_t GameServer::GetOnlineCnt() const
{
	return mAccountTable.GetOnlineCnt();
}

int64_t GameServer::GetAccountCnt() const
{
	return mAccountTable.GetAccountCnt();
}

int64_t GameServer::GetRoomMemberCnt() const
{
	std::lock_guard<std::mutex> lock(mRoomLock);
	return static_cast<int64_t>(mRoomMembers.size());
}

int64_t GameServer::GetDbPendingCnt() const
{
	return mGameDB->GetThread().GetPendingCnt();
}

int64_t GameServer::GetDbFailCnt() const
{
	return mGameDB->GetThread().GetFailCnt();
}

std::ostream& operator<<(std::ostream& out, const GameServer& server)
{
	const NetStat stat = server.GetStat();
	out << "[stat] 세션=" << server.GetSessionCnt()
		<< " 수락=" << server.GetAcceptCnt()
		<< " 해제=" << server.GetReleaseCnt()
		<< " 비정상헤더=" << stat.BadPacketCnt
		<< " 넘침끊김=" << stat.OverflowCnt
		<< " 송신정체끊김=" << stat.SendStallCnt
		<< " 슬롯부족=" << stat.SessionFullCnt
		<< " 잘못된패킷=" << server.GetBadPacketCnt()
		<< " 로그인=" << server.GetOnlineCnt()
		<< " 계정=" << server.GetAccountCnt()
		<< " 방인원=" << server.GetRoomMemberCnt()
		<< " 채팅=" << server.GetChatCnt()
		<< " DB대기=" << server.GetDbPendingCnt()
		<< " DB실패=" << server.GetDbFailCnt()
		<< " 입장기한끊김=" << server.GetEntryTimeoutCnt()
		<< " 무응답끊김=" << server.GetIdleTimeoutCnt()
		<< " 입장확인실패=" << server.GetEntryAuthFailCnt()
		<< " 입장거절=" << server.GetEntryRejectCnt();
	return out;
}
