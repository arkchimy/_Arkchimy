#include <WinSock2.h>
#include <WS2tcpip.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>
#include "EchoClient.h"

constexpr ULONGLONG CONNECT_RETRY_MS = 100;
constexpr ULONGLONG SHUTDOWN_WAIT_MS = 10000;

static bool isAllDone(const std::vector<ClientSession>& sessions)
{
	for (const ClientSession& session : sessions)
	{
		if (session.State != eSessionState::Done)
		{
			return false;
		}
	}
	return true;
}

static void addToSet(const ClientSession& session, fd_set* outReadSet, fd_set* outWriteSet, fd_set* outExceptSet)
{
	switch (session.State)
	{
	case eSessionState::Connecting:
		FD_SET(session.Sock, outWriteSet);
		FD_SET(session.Sock, outExceptSet);
		break;
	case eSessionState::Sending:
		FD_SET(session.Sock, outWriteSet);
		break;
	case eSessionState::Receiving:
	case eSessionState::WaitClose:
	case eSessionState::Paused:
		FD_SET(session.Sock, outReadSet);
		break;
	default:
		break;
	}
}

void EchoClient::createEchoMessages(ClientSession& session)
{
	const int32_t msgCnt = (session.Role == eSessionRole::Burst) ? BURST_MSG_CNT : BATCH_MSG_CNT;
	for (int32_t i = 0; i < msgCnt; ++i)
	{
		PacketHeader header;
		header.Len = static_cast<uint16_t>(sizeof(EchoReq));

		EchoReq req;
		req.Type = eEchoType::EchoReq;
		req.Value = session.NextValue;

		EchoRes res;
		res.Type = eEchoType::EchoRes;
		res.Value = session.NextValue;
		++session.NextValue;

		char* const send = session.SendBuf.data() + i * MSG_SIZE;
		char* const expect = session.ExpectBuf.data() + i * MSG_SIZE;
		memcpy(send, &header, PACKET_HEADER_SIZE);
		memcpy(send + PACKET_HEADER_SIZE, &req, sizeof(req));
		memcpy(expect, &header, PACKET_HEADER_SIZE);
		memcpy(expect + PACKET_HEADER_SIZE, &res, sizeof(res));
	}
	session.BatchSize = msgCnt * MSG_SIZE;
	session.SentSize = 0;
	session.RecvSize = 0;
}

void EchoClient::createBadHeader(ClientSession& session)
{
	PacketHeader header;
	header.Len = (session.ConnectCnt % 2 == 1) ? static_cast<uint16_t>(MAX_PAYLOAD_SIZE + 1) : static_cast<uint16_t>(-1);
	memcpy(session.SendBuf.data(), &header, PACKET_HEADER_SIZE);
	session.BatchSize = PACKET_HEADER_SIZE;
	session.SentSize = 0;
	session.RecvSize = 0;
}

static void closeSocketRst(const SOCKET sock)
{
	LINGER linger{};
	linger.l_onoff = 1;
	linger.l_linger = 0;
	setsockopt(sock, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&linger), sizeof(linger));
	closesocket(sock);
}

EchoClient::~EchoClient()
{
	Stop();
}

bool EchoClient::Start(const ClientConfig& config)
{
	if (mSelectThread.joinable())
	{
		return false;
	}
	mConfig = config;
	mServerAddr = SOCKADDR_IN{};
	mServerAddr.sin_family = AF_INET;
	mServerAddr.sin_port = htons(mConfig.Port);
	if (inet_pton(AF_INET, mConfig.IP.c_str(), &mServerAddr.sin_addr) != 1)
	{
		return false;
	}
	mbStopRequested = false;
	mSelectThread = std::thread(&EchoClient::runSelectLoop, this);
	return true;
}

void EchoClient::TogglePause()
{
	mbPaused = !mbPaused;
}

void EchoClient::Stop()
{
	mbStopRequested = true;
	if (mSelectThread.joinable())
	{
		mSelectThread.join();
	}
}

void EchoClient::runSelectLoop()
{
	const int32_t sessionCnt = mConfig.NormalCnt + mConfig.BadHeaderCnt + mConfig.SendStallCnt + mConfig.BurstCnt;
	std::vector<ClientSession> sessions(sessionCnt);
	for (int32_t i = 0; i < sessionCnt; ++i)
	{
		if (i < mConfig.NormalCnt)
		{
			sessions[i].Role = eSessionRole::Normal;
		}
		else if (i < mConfig.NormalCnt + mConfig.BadHeaderCnt)
		{
			sessions[i].Role = eSessionRole::BadHeader;
		}
		else if (i < mConfig.NormalCnt + mConfig.BadHeaderCnt + mConfig.SendStallCnt)
		{
			sessions[i].Role = eSessionRole::SendStall;
		}
		else
		{
			sessions[i].Role = eSessionRole::Burst;
		}
		const size_t bufSize = (sessions[i].Role == eSessionRole::Burst) ? BURST_BUF_SIZE : BATCH_BUF_SIZE;
		sessions[i].SendBuf.assign(bufSize, 0);
		sessions[i].ExpectBuf.assign(bufSize, 0);
		sessions[i].NextValue = static_cast<uint64_t>(i) << 32;
	}

	ULONGLONG shutdownDeadline = 0;

	while (!isAllDone(sessions))
	{
		bool bAnyEvent = false;

		// Windows select는 한 번에 소켓 64개까지
		for (int32_t begin = 0; begin < sessionCnt; begin += SELECT_GROUP_SIZE)
		{
			const int32_t end = (begin + SELECT_GROUP_SIZE < sessionCnt) ? begin + SELECT_GROUP_SIZE : sessionCnt;

			fd_set readSet;
			fd_set writeSet;
			fd_set exceptSet;
			FD_ZERO(&readSet);
			FD_ZERO(&writeSet);
			FD_ZERO(&exceptSet);
			for (int32_t i = begin; i < end; ++i)
			{
				addToSet(sessions[i], &readSet, &writeSet, &exceptSet);
			}
			if (readSet.fd_count + writeSet.fd_count + exceptSet.fd_count == 0)
			{
				continue; // 빈 집합으로 select하면 WSAEINVAL
			}

			timeval noWait{ 0, 0 };
			const int selectResult = select(0, &readSet, &writeSet, &exceptSet, &noWait);
			if (selectResult == SOCKET_ERROR)
			{
				fprintf(stderr, "[EchoClient] select 실패 err=%d (세션 %d-%d)\n", WSAGetLastError(), begin, end - 1);
				__debugbreak();
			}
			if (selectResult > 0)
			{
				bAnyEvent = true;
				for (int32_t i = begin; i < end; ++i)
				{
					handleEvent(sessions[i], readSet, writeSet, exceptSet);
				}
			}
		}

		for (ClientSession& session : sessions)
		{
			updateIdle(session);
			updatePaused(session);
			updateStallWait(session);
		}

		if (mbStopRequested)
		{
			const ULONGLONG now = GetTickCount64();
			if (shutdownDeadline == 0)
			{
				shutdownDeadline = now + SHUTDOWN_WAIT_MS;
			}
			else if (now >= shutdownDeadline)
			{
				for (ClientSession& session : sessions)
				{
					if (session.State == eSessionState::Sending || session.State == eSessionState::Receiving || session.State == eSessionState::WaitClose ||
						session.State == eSessionState::StallWait)
					{
						++mStat.ShutdownTimeoutCnt;
						closeConnected(session, true);
					}
					else if (session.State == eSessionState::Connecting)
					{
						closesocket(session.Sock);
						session.Sock = INVALID_SOCKET;
						session.State = eSessionState::Done;
					}
				}
			}
		}

		if (!bAnyEvent)
		{
			Sleep(1);
		}
	}
}

void EchoClient::handleEvent(ClientSession& session, const fd_set& readSet, const fd_set& writeSet, const fd_set& exceptSet)
{
	switch (session.State)
	{
	case eSessionState::Connecting:
		if (FD_ISSET(session.Sock, &exceptSet))
		{
			++mStat.ConnectFailCnt;
			closesocket(session.Sock);
			session.Sock = INVALID_SOCKET;
			session.RetryTick = GetTickCount64() + CONNECT_RETRY_MS;
			session.State = eSessionState::Idle;
		}
		else if (FD_ISSET(session.Sock, &writeSet))
		{
			onConnected(session);
		}
		break;
	case eSessionState::Sending:
		if (FD_ISSET(session.Sock, &writeSet))
		{
			onSendable(session);
		}
		break;
	case eSessionState::Receiving:
		if (FD_ISSET(session.Sock, &readSet))
		{
			onReceivable(session);
		}
		break;
	case eSessionState::WaitClose:
		if (FD_ISSET(session.Sock, &readSet))
		{
			onWaitCloseReadable(session);
		}
		break;
	case eSessionState::Paused:
		if (FD_ISSET(session.Sock, &readSet))
		{
			onPausedReadable(session);
		}
		break;
	default:
		break;
	}
}

void EchoClient::updateIdle(ClientSession& session)
{
	if (session.State != eSessionState::Idle)
	{
		return;
	}
	if (mbStopRequested)
	{
		session.State = eSessionState::Done;
		return;
	}
	if (mbPaused)
	{
		return;
	}
	if (GetTickCount64() < session.RetryTick)
	{
		return;
	}
	startConnect(session);
}

void EchoClient::updatePaused(ClientSession& session)
{
	if (session.State != eSessionState::Paused)
	{
		return;
	}
	if (mbPaused && !mbStopRequested)
	{
		return;
	}
	startNextBatch(session);
}

// 서버는 RST로 끊으므로 주기마다 요청을 보내 send 실패로 끊김을 본다
// 루프백은 수신 윈도우가 SO_RCVBUF보다 크게 잡혀 응답이 계속 쌓여야 서버의 WSASend가 막힌다
void EchoClient::updateStallWait(ClientSession& session)
{
	if (session.State != eSessionState::StallWait)
	{
		return;
	}
	// 서버가 끊을 때까지 확인한다 - 클라가 먼저 닫으면 서버의 정체 판정과 엇갈려 두 수가 어긋난다
	const ULONGLONG now = GetTickCount64();
	if (now < session.NextCheckTick)
	{
		return;
	}
	session.NextCheckTick = now + STALL_CHECK_MS;
	if (session.SentSize == session.BatchSize)
	{
		session.SentSize = 0; // 일부만 보냈으면 이어서 보내 패킷 경계를 지킨다
	}
	const int sent = send(session.Sock, session.SendBuf.data() + session.SentSize, session.BatchSize - session.SentSize, 0);
	if (sent != SOCKET_ERROR || WSAGetLastError() == WSAEWOULDBLOCK)
	{
		if (sent != SOCKET_ERROR)
		{
			session.SentSize += sent;
		}
		return;
	}

	const int64_t elapsedMs = static_cast<int64_t>(now - session.ConnectedTick);
	if (mStat.StallClosedCnt == 0 || elapsedMs < mStat.StallMinMs)
	{
		mStat.StallMinMs = elapsedMs;
	}
	if (elapsedMs > mStat.StallMaxMs)
	{
		mStat.StallMaxMs = elapsedMs;
	}
	++mStat.StallClosedCnt;
	closeConnected(session, false);
}

void EchoClient::startConnect(ClientSession& session)
{
	const SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (sock == INVALID_SOCKET)
	{
		++mStat.ConnectFailCnt;
		session.RetryTick = GetTickCount64() + CONNECT_RETRY_MS;
		return;
	}

	u_long nonBlocking = 1;
	ioctlsocket(sock, FIONBIO, &nonBlocking);
	const BOOL noDelay = TRUE; // 작은 send를 OS가 모으지 않게 - 잘린 위치 그대로 서버에 도착하도록
	setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
	if (session.Role == eSessionRole::SendStall)
	{
		// 수신 윈도우는 연결할 때 정해지므로 connect 전에
		const int rcvBuf = STALL_RCVBUF_SIZE;
		setsockopt(sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvBuf), sizeof(rcvBuf));
	}

	++session.ConnectCnt;
	if (connect(sock, reinterpret_cast<const SOCKADDR*>(&mServerAddr), sizeof(mServerAddr)) == SOCKET_ERROR &&
		WSAGetLastError() != WSAEWOULDBLOCK)
	{
		++mStat.ConnectFailCnt;
		closesocket(sock);
		session.RetryTick = GetTickCount64() + CONNECT_RETRY_MS;
		return;
	}
	session.Sock = sock;
	session.State = eSessionState::Connecting;
}

void EchoClient::onConnected(ClientSession& session)
{
	++mStat.ConnectCnt;
	++mStat.ConnectedCnt;
	session.ConnectedTick = GetTickCount64();

	if (mbStopRequested)
	{
		closeConnected(session, false);
		return;
	}

	if (session.Role == eSessionRole::Normal || session.Role == eSessionRole::Burst)
	{
		session.CloseTick = 0;
		if (mConfig.LifeMaxSec > 0)
		{
			std::uniform_int_distribution<int32_t> lifeSec(mConfig.LifeMinSec, mConfig.LifeMaxSec);
			session.CloseTick = GetTickCount64() + static_cast<ULONGLONG>(lifeSec(mRng)) * 1000;
		}
		if (mbPaused)
		{
			session.State = eSessionState::Paused;
			return;
		}
		createEchoMessages(session);
	}
	else if (session.Role == eSessionRole::SendStall)
	{
		createEchoMessages(session);
	}
	else
	{
		createBadHeader(session);
	}
	session.State = eSessionState::Sending;
}

void EchoClient::onSendable(ClientSession& session)
{
	// 잘라 보내 서버가 패킷 경계와 다른 곳에서 잘린 데이터를 받게
	const int32_t chunkSize = (session.Role == eSessionRole::Normal) ? SEND_CHUNK_SIZE : session.BatchSize;
	while (session.SentSize < session.BatchSize)
	{
		const int32_t len = (std::min)(chunkSize, session.BatchSize - session.SentSize);
		const int sent = send(session.Sock, session.SendBuf.data() + session.SentSize, len, 0);
		if (sent == SOCKET_ERROR)
		{
			if (WSAGetLastError() == WSAEWOULDBLOCK)
			{
				return;
			}
			if (session.Role != eSessionRole::BadHeader)
			{
				++mStat.UnexpectedCloseCnt;
			}
			else
			{
				++mStat.BadHeaderSendFailCnt;
			}
			closeConnected(session, true);
			return;
		}
		session.SentSize += sent;
		if (session.Role == eSessionRole::Normal || session.Role == eSessionRole::Burst)
		{
			mStat.PendingRecvBytes += sent;
		}
	}

	if (session.Role == eSessionRole::Normal || session.Role == eSessionRole::Burst)
	{
		session.State = eSessionState::Receiving;
	}
	else if (session.Role == eSessionRole::SendStall)
	{
		session.NextCheckTick = GetTickCount64() + STALL_CHECK_MS;
		session.State = eSessionState::StallWait;
	}
	else
	{
		++mStat.BadHeaderSentCnt;
		session.State = eSessionState::WaitClose;
	}
}

void EchoClient::onReceivable(ClientSession& session)
{
	char buf[BATCH_BUF_SIZE];
	const int32_t want = (std::min)(session.BatchSize - session.RecvSize, static_cast<int32_t>(sizeof(buf)));
	const int received = recv(session.Sock, buf, want, 0);
	if (received == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK)
	{
		return;
	}
	if (received <= 0)
	{
		++mStat.UnexpectedCloseCnt;
		closeConnected(session, true);
		return;
	}

	if (memcmp(buf, session.ExpectBuf.data() + session.RecvSize, received) != 0)
	{
		// 받은 응답이 기대와 다르다 - 위치를 남기고 그 자리에서 멈춘다
		int32_t offset = 0;
		while (buf[offset] == session.ExpectBuf[session.RecvSize + offset])
		{
			++offset;
		}
		fprintf(stderr, "[EchoClient] 응답 불일치: 접속 %u번째, 묶음 안 위치 %d, 기대 0x%02X, 받음 0x%02X\n", session.ConnectCnt,
			session.RecvSize + offset, static_cast<unsigned char>(session.ExpectBuf[session.RecvSize + offset]),
			static_cast<unsigned char>(buf[offset]));
		__debugbreak();
	}
	session.RecvSize += received;
	mStat.PendingRecvBytes -= received;

	if (session.RecvSize == session.BatchSize)
	{
		onBatchDone(session);
	}
}

void EchoClient::onBatchDone(ClientSession& session)
{
	++mStat.BatchCnt;
	startNextBatch(session);
}

void EchoClient::startNextBatch(ClientSession& session)
{
	if (mbStopRequested)
	{
		closeConnected(session, false);
		return;
	}
	if (mbPaused)
	{
		session.State = eSessionState::Paused;
		return;
	}
	if (session.CloseTick != 0 && GetTickCount64() >= session.CloseTick)
	{
		const bool bRst = (session.ConnectCnt % 2 == 0);
		if (bRst)
		{
			++mStat.RstCloseCnt;
		}
		else
		{
			++mStat.FinCloseCnt;
		}
		closeConnected(session, bRst);
		return;
	}
	createEchoMessages(session);
	session.State = eSessionState::Sending;
}

void EchoClient::onPausedReadable(ClientSession& session)
{
	char buf[64];
	const int received = recv(session.Sock, buf, sizeof(buf), 0);
	if (received == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK)
	{
		return;
	}
	if (received > 0)
	{
		fprintf(stderr, "[EchoClient] 일시정지 중 응답이 더 옴: 접속 %u번째, %d바이트\n", session.ConnectCnt, received);
		__debugbreak();
	}
	++mStat.UnexpectedCloseCnt;
	closeConnected(session, true);
}

void EchoClient::onWaitCloseReadable(ClientSession& session)
{
	char buf[64];
	const int received = recv(session.Sock, buf, sizeof(buf), 0);
	if (received == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK)
	{
		return;
	}
	if (received > 0)
	{
		fprintf(stderr, "[EchoClient] 비정상 세션에 데이터가 옴: %d바이트\n", received);
		__debugbreak();
	}
	++mStat.BadHeaderClosedCnt;
	closeConnected(session, false);
}

void EchoClient::closeConnected(ClientSession& session, const bool bRst)
{
	if (session.Role == eSessionRole::Normal || session.Role == eSessionRole::Burst)
	{
		mStat.PendingRecvBytes -= session.SentSize - session.RecvSize;
		session.SentSize = 0; // 다시 접속한 뒤 또 닫혀도 두 번 빼지 않게
		session.RecvSize = 0;
	}
	if (bRst)
	{
		closeSocketRst(session.Sock);
	}
	else
	{
		closesocket(session.Sock);
	}
	session.Sock = INVALID_SOCKET;
	--mStat.ConnectedCnt;
	session.State = mbStopRequested ? eSessionState::Done : eSessionState::Idle;
}
