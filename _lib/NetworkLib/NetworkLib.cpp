#include <WinSock2.h> // MSWSock.h보다 먼저 와야 한다
#include <MSWSock.h>
#include <cstdio>
#include "NetworkLib.h"
#include "Assert.h"
#include "IoOverlapped.h"
#include "ListenSocket.h"
#include "Memory.h"
#include "PacketHeader.h"
#include "ParserLib.h"
#include "Profiler.h"
#include "Session.h"
#include "SocketUtil.h"
#include "WorkerCounter.h"

// 수신 링 > 최대 패킷 - 완성된 패킷을 매번 다 꺼내므로 수신 링이 가득 찰 수 없다
static_assert(RECV_RING_SIZE > MAX_PACKET_SIZE, "수신 링은 최대 패킷보다 커야 한다");
static_assert(SEND_RING_SIZE >= MAX_PACKET_SIZE, "송신 링에는 최대 패킷이 하나는 들어가야 한다 - 아니면 큰 패킷을 보내는 즉시 끊긴다");

static thread_local int tWorkerIdx = -1;
// 객체가 여럿이면(게임 서버 + 운영자 서버) 다른 객체의 워커는 이 객체에게 워커 밖 스레드다
static thread_local const NetworkLib* tWorkerOwner = nullptr;
static thread_local std::vector<Session*> tlsSendTargets; // 세션마다 카운트를 하나씩 잡고 있다

// IOCP 자체가 실패하면 복구할 수 없다 - 로그를 남기고 멈춘다(덤프가 잡도록 __debugbreak)
static void crashOnIocpFailure(const char* step, const DWORD err)
{
	fprintf(stderr, "[NetworkLib] %s 실패 err=%lu\n", step, err);
	__debugbreak();
}

// 공개 함수 오용(Unhold가 Hold보다 많음 등) - 조용히 깨지지 않게 그 자리에서 멈춘다
static void crashOnApiMisuse(const char* what, const uint64_t id)
{
	fprintf(stderr, "[NetworkLib] API 오용: %s id=%llu\n", what, static_cast<unsigned long long>(id));
	__debugbreak();
}

static int64_t getNowQPC()
{
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	return now.QuadPart;
}

WsadataRAII::WsadataRAII()
{
	WSADATA wsa;
	// WSAStartup은 반환값으로 에러를 돌려준다
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
	{
		__debugbreak();
	}
}

WsadataRAII::~WsadataRAII()
{
	WSACleanup();
}
static int64_t CAS(volatile int64_t* point, int64_t exChange, int64_t compare)
{
	return InterlockedCompareExchange64(point, exChange, compare);
}

bool LoadNetConfig(const char* path, NetConfig* outConfig, NetError* outError)
{
	Assert(outConfig != nullptr, "LoadNetConfig: outConfig가 nullptr");
	Assert(outError != nullptr, "LoadNetConfig: outError가 nullptr");

	*outError = NetError{};
	utility::stDebug debug;
	const std::unique_ptr<utility::Parser> parser = utility::Parser::CreateParser(path, debug);
	if (parser == nullptr)
	{
		outError->Step = "cfg 파일 읽기";
		outError->Code = debug.err;
		return false;
	}

	NetConfig& config = *outConfig;
	if (!parser->Get("port", config.Port))
	{
		outError->Step = "cfg port 누락 또는 숫자 아님";
		return false;
	}
	if (!parser->Get("workerCnt", config.WorkerCnt))
	{
		outError->Step = "cfg workerCnt 누락 또는 숫자 아님";
		return false;
	}
	if (!parser->Get("maxSession", config.MaxSession))
	{
		outError->Step = "cfg maxSession 누락 또는 숫자 아님";
		return false;
	}

	parser->Get("backlog", config.Backlog);
	parser->Get("iocpConcurrency", config.IocpConcurrency);
	parser->Get("slotCnt", config.SlotCnt);
	parser->Get("gqcsEx", config.bGqcsEx);
	parser->Get("gqcsBatch", config.GqcsBatch);
	parser->Get("skipOnSuccess", config.bSkipOnSuccess);
	parser->Get("mergeSends", config.bMergeSends);
	parser->Get("sendStallSec", config.SendStallSec);
	parser->Get("sendBufZero", config.bSendBufZero);
	parser->Get("testSendCompleteDelayMs", config.TestSendCompleteDelayMs);
	parser->Get("skipLoopLimit", config.SkipLoopLimit);
	parser->Get("tcpNoDelay", config.bTcpNoDelay);

	// 0 이하면 시작은 되지만 동작이 깨진다(워커 0이면 Stop이 끝나지 않는다)
	if (config.WorkerCnt < 1)
	{
		outError->Step = "cfg workerCnt 값 오류(1 이상)";
		return false;
	}
	if (config.MaxSession < 1)
	{
		outError->Step = "cfg maxSession 값 오류(1 이상)";
		return false;
	}
	if (config.SlotCnt < 1)
	{
		outError->Step = "cfg slotCnt 값 오류(1 이상)";
		return false;
	}
	return true;
}
bool NetworkLib::Start(const NetConfig& config)
{
	// 실행 중에 다시 부르면 워커가 더 뜨고 빈 슬롯 번호가 중복된다 - Stop 뒤에만 다시 시작
	std::lock_guard<std::mutex> startStopLock(mStartStopLock);
	if (mIOCP != nullptr)
	{
		setNetError("이미 시작됨", 0);
		return false;
	}

	{
		std::lock_guard<std::mutex> errorLock(mNetErrorLock);
		mNetError = NetError{};
	}

	// 워커가 뜨기 전에 복사 - 워커가 락 없이 읽는다
	mConfig = config;
	mConfig.GqcsBatch = (config.GqcsBatch < 1) ? 1 : config.GqcsBatch;
	mConfig.SendStallSec = (config.SendStallSec < 0) ? 0 : config.SendStallSec;
	mConfig.IocpConcurrency = (config.IocpConcurrency < 0) ? 0 : config.IocpConcurrency;
	mConfig.SkipLoopLimit = (config.SkipLoopLimit < 0) ? 0 : config.SkipLoopLimit;

	// 즉시 완료 처리는 모든 세션에 같은 설정이 걸렸다고 가정한다
	if (mConfig.bSkipOnSuccess && !IsIfsTcpSocket())
	{
		mConfig.bSkipOnSuccess = false;
	}

	// Session은 mutex 때문에 이동이 안 돼 resize 대신 swap
	std::vector<Session> sessions(mConfig.MaxSession);
	mSessions.swap(sessions);
	mFreeIdx.clear();
	mFreeIdx.reserve(mConfig.MaxSession);
	for (int32_t i = mConfig.MaxSession - 1; i >= 0; --i)
	{
		Session& session = mSessions[i];
		session.mIdx = i;
		mFreeIdx.push_back(i);
	}

	mWorkerCounters.clear();
	for (int i = 0; i < mConfig.WorkerCnt; ++i)
	{
		mWorkerCounters.push_back(MakeUnique<WorkerCounter>());
	}

	if (!initIOCP(mConfig.WorkerCnt))
	{
		return false;
	}

	const char* listenStep = nullptr;
	int32_t listenErr = 0;
	mListenSock = CreateListenSocket(mConfig.Port, mConfig.bLoopbackOnly, mConfig.Backlog, &listenStep, &listenErr);
	if (mListenSock == INVALID_SOCKET)
	{
		setNetError(listenStep, listenErr);
		return false;
	}

	// 완료 키 0 = 리슨 소켓
	if (CreateIoCompletionPort(reinterpret_cast<HANDLE>(mListenSock), mIOCP, 0, 0) == nullptr)
	{
		setNetError("리슨 소켓 IOCP 등록", static_cast<int32_t>(GetLastError()));
		return false;
	}

	InterlockedExchange(&mbRunning, 1);
	mAcceptOvs.resize(mConfig.SlotCnt);
	for (AcceptOv& ov : mAcceptOvs)
	{
		if (!postAccept(ov))
		{
			return false;
		}
	}

	if (mConfig.SendStallSec > 0)
	{
		LARGE_INTEGER freq;
		QueryPerformanceFrequency(&freq);
		mQpcFreq = freq.QuadPart;
		mWatchStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		if (mWatchStopEvent == nullptr)
		{
			setNetError("감시 스레드 이벤트 생성", static_cast<int32_t>(GetLastError()));
			return false;
		}
		mWatchThread = std::thread(&NetworkLib::runSendStallWatch, this);
	}

	return true;
}

NetworkLib::NetworkLib() = default;

// 종료 절차를 건너뛰어도 join 안 된 std::thread 소멸로 terminate되지 않게
NetworkLib::~NetworkLib()
{
	Stop();
}

// socket() 실패로 mbRunning이 이미 0이어도 불리므로 mIOCP로 중복 호출을 막는다
void NetworkLib::Stop()
{
	std::lock_guard<std::mutex> startStopLock(mStartStopLock);
	if (mIOCP == nullptr)
	{
		return;
	}

	InterlockedExchange(&mbRunning, 0);
	stopSendStallWatch(); // 세션을 끊는 동안 감시가 같은 세션을 잡지 않게 먼저 멈춘다
	closesocket(mListenSock); // 걸린 AcceptEx가 모두 실패로 완료된다

	// 종료 직전에 수락된 세션을 놓치지 않게 취소를 대기 루프 안에서 반복한다
	const ULONGLONG waitStart = GetTickCount64();
	bool bReported = false;
	while (true)
	{
		for (Session& session : mSessions)
		{
			if (tryIncIoCount(session))
			{
				requestDisconnect(session);
				decIoCount(session);
			}
		}

		bool bAllFree = false;
		{
			std::lock_guard<std::mutex> freeLock(mFreeLock);
			bAllFree = (mFreeIdx.size() == mSessions.size());
		}
		if (bAllFree && mPendingAcceptCnt == 0)
		{
			break;
		}
		// 오래 안 끝나면 원인 후보를 남긴다(대개 UnholdSession 누락) - Stop이 안 끝나면 GetNetError를 읽을 쪽이 없다
		if (!bReported && GetTickCount64() - waitStart > 10000)
		{
			bReported = true;
			int32_t heldSessionCnt = 0;
			int32_t firstIdx = -1;
			for (const Session& session : mSessions)
			{
				if (session.mHoldCnt != 0)
				{
					++heldSessionCnt;
					firstIdx = (firstIdx < 0) ? session.mIdx : firstIdx;
				}
			}
			fprintf(stderr, "[NetworkLib] Stop 대기 10초 초과 - 붙잡힌 세션 %d개(첫 슬롯 %d), 수락 대기 %ld\n", heldSessionCnt, firstIdx, mPendingAcceptCnt);
		}
		Sleep(10);
	}
	// 수락 대기가 0이 된 뒤에 지운다 - 그 전에는 워커가 이 값을 읽는다
	mListenSock = INVALID_SOCKET;

	stopWorkers();
}

int64_t NetworkLib::GetSessionCnt() const
{
	return mAcceptCnt - mReleaseCnt;
}

int64_t NetworkLib::GetAcceptCnt() const
{
	return mAcceptCnt;
}

int64_t NetworkLib::GetReleaseCnt() const
{
	return mReleaseCnt;
}

NetError NetworkLib::GetNetError() const
{
	std::lock_guard<std::mutex> errorLock(mNetErrorLock);
	return mNetError;
}

void NetworkLib::setNetError(const char* step, const int32_t code)
{
	std::lock_guard<std::mutex> errorLock(mNetErrorLock);
	if (mNetError.Step == nullptr)
	{
		mNetError.Step = step;
		mNetError.Code = code;
	}
}

bool NetworkLib::initIOCP(const int workerCnt)
{
	// 마지막 인자 = 동시에 깨워 일할 스레드 수(0이면 코어 수)
	mIOCP = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, static_cast<DWORD>(mConfig.IocpConcurrency));
	if (mIOCP == nullptr)
	{
		setNetError("CreateIoCompletionPort", static_cast<int32_t>(GetLastError()));
		return false;
	}

	for (int i = 0; i < workerCnt; ++i)
	{
		mWorkers.emplace_back(mConfig.bGqcsEx ? &NetworkLib::runWorkerLoopGqcsEx : &NetworkLib::runWorkerLoopGQCS, this, i);
	}
	return true;
}

void NetworkLib::stopWorkers()
{
	if (mIOCP == nullptr)
	{
		return;
	}

	// 종료 신호 = 키 0 + overlapped nullptr
	for (size_t i = 0; i < mWorkers.size(); ++i)
	{
		if (!PostQueuedCompletionStatus(mIOCP, 0, 0, nullptr))
		{
			crashOnIocpFailure("PQCS(종료 신호)", GetLastError());
		}
	}
	for (std::thread& worker : mWorkers)
	{
		worker.join();
	}
	mWorkers.clear();

	CloseHandle(mIOCP);
	mIOCP = nullptr;
}

// 등록이 실패해도 슬롯을 버리지 않고 다시 건다 - 걸린 AcceptEx 수를 고정으로
bool NetworkLib::postAccept(AcceptOv& ov)
{
	while (mbRunning)
	{
		SOCKET acceptSocket = INVALID_SOCKET;
		int socketErr = 0;
		{
			ProfileScope socketScope("AcceptEx_Socket");
			acceptSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
			if (acceptSocket == INVALID_SOCKET)
			{
				socketErr = WSAGetLastError(); // 소멸자의 기록 코드가 덮어쓰기 전에 읽는다
			}
		}

		if (acceptSocket == INVALID_SOCKET)
		{
			setNetError("AcceptEx 소켓 생성", socketErr);
			InterlockedExchange(&mbRunning, 0);
			return false;
		}

		MemSet(static_cast<OVERLAPPED*>(&ov), 0, sizeof(OVERLAPPED));
		ov.Type = eIoType::Accept;
		ov.AcceptSocket = acceptSocket;

		DWORD bytesReceived = 0;
		BOOL bOk = FALSE;
		int err = 0;
		// AcceptEx 전에 올린다 - 완료가 먼저 처리돼 -1이 앞서지 않게
		InterlockedIncrement(&mPendingAcceptCnt);
		{
			ProfileScope postScope("AcceptEx_Post");
			bOk = AcceptEx(mListenSock, acceptSocket, ov.Buffer, 0,
				sizeof(SOCKADDR_IN) + 16, sizeof(SOCKADDR_IN) + 16, &bytesReceived, &ov);
			if (!bOk)
			{
				err = WSAGetLastError();
			}
		}

		if (bOk || err == WSA_IO_PENDING)
		{
			return true;
		}
		InterlockedDecrement(&mPendingAcceptCnt);
		closesocket(acceptSocket);
	}
	return false;
}

void NetworkLib::onAcceptComplete(AcceptOv& ov, const BOOL bOk)
{
	// 재등록하면 같은 버퍼를 덮어쓰므로 소켓과 주소를 먼저 꺼내 둔다
	const SOCKET sock = ov.AcceptSocket;
	SOCKADDR_IN remoteAddr{};
	if (bOk)
	{
		SOCKADDR* localAddr = nullptr;
		SOCKADDR* remoteSockAddr = nullptr;
		int localLen = 0;
		int remoteLen = 0;
		// AcceptEx를 걸 때 넘긴 값과 같아야 한다
		GetAcceptExSockaddrs(ov.Buffer, 0, sizeof(SOCKADDR_IN) + 16, sizeof(SOCKADDR_IN) + 16,
			&localAddr, &localLen, &remoteSockAddr, &remoteLen);
		remoteAddr = *reinterpret_cast<const SOCKADDR_IN*>(remoteSockAddr);
	}
	postAccept(ov);
	acceptSession(sock, bOk, remoteAddr);
	InterlockedDecrement(&mPendingAcceptCnt);
}

void NetworkLib::acceptSession(const SOCKET sock, const BOOL bOk, const SOCKADDR_IN& remoteAddr)
{
	if (!bOk)
	{
		closesocket(sock);
		return;
	}

	// AcceptEx로 받은 소켓은 이걸 해야 getpeername/shutdown이 동작한다
	if (setsockopt(sock, SOL_SOCKET, SO_UPDATE_ACCEPT_CONTEXT,
			reinterpret_cast<char*>(&mListenSock), sizeof(mListenSock)) == SOCKET_ERROR)
	{
		CloseReset(sock);
		return;
	}
	if (mConfig.bSendBufZero)
	{
		// [실험용] 송신 버퍼 0 - 데이터는 완료 전까지 송신 링에 그대로 있어 안전하다
		const int zero = 0;
		setsockopt(sock, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&zero), sizeof(zero));
	}
	if (mConfig.bTcpNoDelay)
	{
		// 모으는 범위는 한 번에 꺼낸 완료뿐이라 부하가 낮으면 작은 송신이 잦다. 실패해도 지연만 생기므로 연결은 둔다
		const BOOL bNoDelay = TRUE;
		setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&bNoDelay), sizeof(bNoDelay));
	}

	Session* const session = allocSession();
	if (session == nullptr)
	{
		InterlockedIncrement64(&mSessionFullCnt);
		CloseReset(sock);
		return;
	}

	if (CreateIoCompletionPort(reinterpret_cast<HANDLE>(sock), mIOCP, reinterpret_cast<ULONG_PTR>(session), 0) == nullptr)
	{
		CloseReset(sock);
		freeSession(*session);
		return;
	}

	// 이 소켓만 설정이 빠지면 즉시 완료가 두 번 처리되므로 실패하면 받지 않는다
	if (mConfig.bSkipOnSuccess &&
		!SetFileCompletionNotificationModes(reinterpret_cast<HANDLE>(sock), FILE_SKIP_COMPLETION_PORT_ON_SUCCESS | FILE_SKIP_SET_EVENT_ON_HANDLE))
	{
		CloseReset(sock);
		freeSession(*session);
		return;
	}

	session->mSock = sock;
	InterlockedIncrement64(&mAcceptCnt);

	// 수락 처리용 카운트를 먼저 잡는다 - 0인 채로 OnAccept를 부르면 그 안의 Disconnect가 실패하고 OnRelease가 먼저 올 수 있다
	InterlockedExchange64(&session->mIoCount, 1);
	OnAccept(session->mID, remoteAddr);
	postRecv(*session); // OnAccept 뒤에 건다 - OnRecv가 OnAccept보다 먼저 불리지 않게
	decIoCount(*session);
}

// 즉시 끝난 수신은 완료 통지가 오지 않아 여기서 처리하고 다시 건다(재귀 대신 반복)
void NetworkLib::postRecv(Session& session)
{
	int32_t immediateCnt = 0;
	while (!session.mbDisconnect)
	{
		MemSet(static_cast<OVERLAPPED*>(&session.mRecvOv), 0, sizeof(OVERLAPPED));
		session.mRecvOv.Type = eIoType::Recv;

		WSABUF bufs[2];
		const int32_t bufCnt = session.mRecvBuf.GetWriteBufs(bufs);
		DWORD flags = 0;
		DWORD received = 0;

		// WSARecv 전에 올린다 - 완료가 먼저 처리돼 0으로 떨어지지 않게
		InterlockedIncrement64(&session.mIoCount);
		int ret = 0;
		int err = 0;
		{
			ProfileScope recvScope("WSARecv");
			const int64_t callStart = getNowQPC();
			ret = WSARecv(session.mSock, bufs, bufCnt, &received, &flags, &session.mRecvOv, nullptr);
			if (ret == SOCKET_ERROR)
			{
				err = WSAGetLastError();
			}
			if (tWorkerOwner == this)
			{
				WorkerCounter& counter = *mWorkerCounters[tWorkerIdx];
				CountIoResult(ret, err, getNowQPC() - callStart, &counter.RecvSyncCnt, &counter.RecvSyncTicks, &counter.RecvPendingCnt, &counter.RecvPendingTicks);
			}
		}
		if (ret == SOCKET_ERROR)
		{
			if (err != WSA_IO_PENDING)
			{
				requestDisconnect(session);
				decIoCount(session);
				return;
			}
		}
		else if (mConfig.bSkipOnSuccess)
		{
			// 호출한 쪽이 카운트를 잡고 있어 먼저 반납해도 해제되지 않는다
			const bool bAlive = completeRecv(session, received);
			decIoCount(session);
			if (!bAlive)
			{
				requestDisconnect(session);
				return;
			}
			// 반복 중 쌓인 송신을 묶음 끝까지 미루면 송신 링이 넘친다 - 이 세션만 바로 보낸다
			if (mConfig.SkipLoopLimit > 0)
			{
				postSend(session);
				if (++immediateCnt >= mConfig.SkipLoopLimit)
				{
					if (!session.mbDisconnect)
					{
						// 차례를 큐 뒤로 - 다른 세션의 완료가 이 반복 뒤에서 기다리지 않게
						postRecvContinue(session);
					}
					return;
				}
			}
			continue;
		}

		// 확인과 WSARecv 사이에 온 끊기 요청은 이 수신을 못 잡는다 - 걸고 나서 다시 확인
		if (session.mbDisconnect)
		{
			CancelIoEx(reinterpret_cast<HANDLE>(session.mSock), &session.mRecvOv);
		}
		return;
	}
}

void NetworkLib::onRecvComplete(Session& session, const BOOL bOk, const DWORD transferred)
{
	if (!bOk || !completeRecv(session, transferred))
	{
		// 보내기만 닫고 읽지 않는 상대면 송신이 끝나지 않으므로 걸린 송신도 취소한다
		requestDisconnect(session);
		decIoCount(session);
		return;
	}
	postRecv(session);
	decIoCount(session);
}

bool NetworkLib::completeRecv(Session& session, const DWORD transferred)
{
	Assert(tWorkerOwner == this, "completeRecv: 워커가 아닌 스레드에서 수신 처리");
	if (transferred == 0)
	{
		return false;
	}

	session.mRecvBuf.MoveWrite(static_cast<int32_t>(transferred));
	AddSingleWriter(mWorkerCounters[tWorkerIdx]->RecvBytes, transferred);

	char packet[MAX_PACKET_SIZE];
	int64_t packetCnt = 0;
	while (!session.mbDisconnect) // OnRecv 안에서 끊겼으면 남은 패킷은 버린다
	{
		PacketHeader header{};
		if (!session.mRecvBuf.Peek(reinterpret_cast<char*>(&header), PACKET_HEADER_SIZE))
		{
			break;
		}
		if (header.Len > MAX_PAYLOAD_SIZE)
		{
			// 패킷 경계를 잃었으므로 이후 바이트도 믿을 수 없다
			InterlockedIncrement64(&mBadPacketCnt);
			requestDisconnect(session);
			break;
		}

		const int32_t packetSize = PACKET_HEADER_SIZE + header.Len;
		if (!session.mRecvBuf.Peek(packet, packetSize))
		{
			break;
		}
		session.mRecvBuf.Pop(packetSize);

		const char* payload = packet + PACKET_HEADER_SIZE;
		++packetCnt;
		OnRecv(session.mID, payload, header.Len);
	}
	if (!mConfig.bMergeSends)
	{
		flushSends(); // 컨텐츠가 잡았던 락 밖에서 보낸다
	}

	WorkerCounter& counter = *mWorkerCounters[tWorkerIdx];
	AddSingleWriter(counter.RecvPacketCnt, packetCnt);
	AddSingleWriter(counter.RecvCompleteCnt, 1);
	return true;
}

// 반환값이 없다 - 못 넣는 경우는 모두 그 세션이 끝났다는 뜻이고 OnRelease로 알린다
void NetworkLib::SendPacket(const uint64_t id, const char* payload, const int32_t len)
{
	if (len < 0 || len > MAX_PAYLOAD_SIZE)
	{
		// 조용히 버리면 메시지가 사라진 것을 모른다
		crashOnApiMisuse("SendPacket 길이 범위 밖", id);
	}
	Session* const session = findSession(id);
	if (session == nullptr)
	{
		return;
	}
	marshalToSendBuf(*session, payload, len);
	decIoCount(*session);
}

void NetworkLib::marshalToSendBuf(Session& session, const char* payload, const int32_t len)
{
	if (session.mbDisconnect)
	{
		return;
	}

	PacketHeader header;
	header.Len = static_cast<uint16_t>(len);
	const int32_t packetSize = PACKET_HEADER_SIZE + len;
	bool bPushed = false;
	{
		std::lock_guard<std::mutex> sendLock(session.mSendLock);
		// 헤더와 페이로드 중 하나만 들어가면 스트림이 깨진다
		if (session.mSendBuf.GetFreeSize() >= packetSize)
		{
			session.mSendBuf.Push(reinterpret_cast<const char*>(&header), PACKET_HEADER_SIZE);
			session.mSendBuf.Push(payload, len);
			bPushed = true;
		}
	}
	if (!bPushed)
	{
		InterlockedIncrement64(&mOverflowCnt);
		requestDisconnect(session);
		return;
	}
	if (tWorkerOwner != this)
	{
		requestSendToWorker(session); // 이 객체의 워커가 아니면 flushSends가 없다 - 워커에게 맡긴다
		return;
	}
	AddSingleWriter(mWorkerCounters[tWorkerIdx]->SendPacketCnt, 1);
	addSendTarget(session);
}

// 워커 밖 스레드용: 송신 중 표시를 잡고 0바이트 송신 완료로 넘긴다 - 워커의 onSendComplete가 링에 쌓인 것을 보낸다
bool NetworkLib::requestSendToWorker(Session& session)
{
	{
		std::lock_guard<std::mutex> sendLock(session.mSendLock);
		if (session.mbSendFlag || session.mSendBuf.GetUseSize() == 0)
		{
			return false;
		}
		session.mbSendFlag = true;
		// 아직 WSASend 전이라 미래 시각으로 둔다 - 큐 대기를 송신 정체로 세지 않게. 플래그와 같은 락 안에서 적는다
		session.mWsaSendQPC = INT64_MAX;
	}

	InterlockedIncrement64(&session.mIoCount);
	MemSet(static_cast<OVERLAPPED*>(&session.mSendOv), 0, sizeof(OVERLAPPED));
	session.mSendOv.Type = eIoType::Send;
	if (!PostQueuedCompletionStatus(mIOCP, 0, reinterpret_cast<ULONG_PTR>(&session), &session.mSendOv))
	{
		crashOnIocpFailure("PQCS(송신 요청)", GetLastError());
	}
	return true;
}

// 걸린 수신이 없는 순간이라 mRecvOv를 다시 쓴다 - 한 세션의 수신은 여전히 하나뿐
void NetworkLib::postRecvContinue(Session& session)
{
	Assert(tWorkerOwner == this, "postRecvContinue: 워커가 아닌 스레드");
	InterlockedIncrement64(&session.mIoCount);
	MemSet(static_cast<OVERLAPPED*>(&session.mRecvOv), 0, sizeof(OVERLAPPED));
	session.mRecvOv.Type = eIoType::RecvContinue;
	AddSingleWriter(mWorkerCounters[tWorkerIdx]->SkipYieldCnt, 1);
	if (!PostQueuedCompletionStatus(mIOCP, 0, reinterpret_cast<ULONG_PTR>(&session), &session.mRecvOv))
	{
		crashOnIocpFailure("PQCS(수신 다시 걸기)", GetLastError());
	}
}

void NetworkLib::addSendTarget(Session& session)
{
	if (InterlockedExchange(&session.mbSendTarget, 1) != 0)
	{
		return; // 이미 다른 워커의 목록에 있으면 그 워커가 이번 것도 같이 보낸다
	}
	InterlockedIncrement64(&session.mIoCount);
	tlsSendTargets.push_back(&session);
}

void NetworkLib::flushSends()
{
	for (Session* session : tlsSendTargets)
	{
		// 링을 읽기 전에 내린다 - 그 뒤에 넣은 스레드는 자기 목록에 다시 올린다
		InterlockedExchange(&session->mbSendTarget, 0);
		postSend(*session);
		decIoCount(*session);
	}
	tlsSendTargets.clear();
}

void NetworkLib::Disconnect(const uint64_t id)
{
	Session* const session = findSession(id);
	if (session == nullptr)
	{
		return;
	}
	requestDisconnect(*session);
	decIoCount(*session);
}

// 호출하는 쪽이 카운트를 잡고 있어야 mSock이 유효하다
void NetworkLib::requestDisconnect(Session& session)
{
	InterlockedExchange(&session.mbDisconnect, 1);
	CancelIoEx(reinterpret_cast<HANDLE>(session.mSock), nullptr);
}

// 링 확인과 mbSendFlag 변경은 한 락 안에서 - 나뉘면 데이터가 링에 남은 채 아무도 보내지 않는다
void NetworkLib::postSend(Session& session)
{
	int32_t immediateCnt = 0;
	while (!session.mbDisconnect)
	{
		WSABUF bufs[2];
		int32_t bufCnt = 0;
		{
			std::lock_guard<std::mutex> sendLock(session.mSendLock);
			if (session.mbSendFlag)
			{
				return; // 송신 중 - 완료 쪽이 이어서 보낸다
			}
			bufCnt = session.mSendBuf.GetReadBufs(bufs);
			if (bufCnt == 0)
			{
				return;
			}
			session.mbSendFlag = true;
			session.mWsaSendQPC = getNowQPC();
		}

		MemSet(static_cast<OVERLAPPED*>(&session.mSendOv), 0, sizeof(OVERLAPPED));
		session.mSendOv.Type = eIoType::Send;
		DWORD sent = 0;
		InterlockedIncrement64(&session.mIoCount);
		int ret = 0;
		int err = 0;
		{
			ProfileScope sendScope("WSASend");
			const int64_t callStart = getNowQPC();
			ret = WSASend(session.mSock, bufs, bufCnt, &sent, 0, &session.mSendOv, nullptr);
			if (ret == SOCKET_ERROR)
			{
				err = WSAGetLastError();
			}
			if (tWorkerOwner == this)
			{
				WorkerCounter& counter = *mWorkerCounters[tWorkerIdx];
				CountIoResult(ret, err, getNowQPC() - callStart, &counter.SendSyncCnt, &counter.SendSyncTicks, &counter.SendPendingCnt, &counter.SendPendingTicks);
			}
		}
		if (ret == SOCKET_ERROR)
		{
			if (err != WSA_IO_PENDING)
			{
				requestDisconnect(session);
				decIoCount(session);
				return;
			}
		}
		else if (mConfig.bSkipOnSuccess)
		{
			// 호출한 쪽이 카운트를 잡고 있어 먼저 반납해도 해제되지 않는다
			completeSend(session, sent);
			decIoCount(session);
			if (mConfig.SkipLoopLimit > 0 && ++immediateCnt >= mConfig.SkipLoopLimit)
			{
				// 남은 것은 워커 밖 스레드의 송신과 같은 길로 큐 뒤에 넘긴다
				Assert(tWorkerOwner == this, "postSend: 워커가 아닌 스레드에서 송신 즉시 완료 처리");
				if (requestSendToWorker(session))
				{
					AddSingleWriter(mWorkerCounters[tWorkerIdx]->SkipYieldCnt, 1);
				}
				return;
			}
			continue;
		}

		// postRecv와 같은 이유 - 걸고 나서 끊기 요청을 다시 확인
		if (session.mbDisconnect)
		{
			CancelIoEx(reinterpret_cast<HANDLE>(session.mSock), &session.mSendOv);
		}
		return;
	}
}

// 실패면 플래그를 내리지 않아 더 보내지 않는다
void NetworkLib::onSendComplete(Session& session, const BOOL bOk, const DWORD transferred)
{
	if (!bOk)
	{
		requestDisconnect(session);
		decIoCount(session);
		return;
	}
	if (mConfig.TestSendCompleteDelayMs > 0)
	{
		Sleep(mConfig.TestSendCompleteDelayMs); // [시험 전용]
	}
	completeSend(session, transferred);
	postSend(session);
	decIoCount(session);
}

void NetworkLib::completeSend(Session& session, const DWORD transferred)
{
	int64_t wsaSendQPC = 0;
	{
		std::lock_guard<std::mutex> sendLock(session.mSendLock);
		session.mSendBuf.Pop(static_cast<int32_t>(transferred));
		session.mbSendFlag = false;
		wsaSendQPC = session.mWsaSendQPC; // 플래그를 내리면 다른 워커가 덮어쓸 수 있어 락 안에서 읽는다
	}
	// 0바이트는 실제 송신이 아니라 워커에 넘긴 차례다
	if (tWorkerOwner != this || transferred == 0)
	{
		return;
	}
	WorkerCounter& counter = *mWorkerCounters[tWorkerIdx];
	AddSingleWriter(counter.SendCompleteCnt, 1);
	AddSingleWriter(counter.SendBytes, transferred);
	AddSingleWriter(counter.SendWaitTicks, getNowQPC() - wsaSendQPC);
}

// 그 자리에서 해제하면 OnRelease가 재진입해 컨텐츠가 쥔 락을 다시 잡을 수 있다 - 항상 IOCP를 거쳐 워커가 해제한다
void NetworkLib::decIoCount(Session& session)
{
	if (InterlockedDecrement64(&session.mIoCount) != 0)
	{
		return;
	}
	postReleasePQCS(session);
}

// OnRelease는 슬롯을 돌려주기 전에 - 콜백 도중 슬롯이 재사용되지 않게
void NetworkLib::releaseSession(Session& session)
{
	Assert(session.mHoldCnt == 0, "releaseSession: 붙잡힌 세션이 해제됨(UnholdSession 짝 어긋남)");
	CloseReset(session.mSock);
	session.mSock = INVALID_SOCKET;
	OnRelease(session.mID);

	InterlockedExchange(&session.mbDisconnect, 0);
	session.mbSendFlag = false;
	session.mSendBuf.Clear();
	session.mRecvBuf.Clear();
	InterlockedIncrement64(&mReleaseCnt);
	freeSession(session);
}

// 끊기 요청만 받고 아직 해제되지 않은 세션은 허용한다 - OnRelease가 마지막 UnholdSession 뒤로 미뤄진다
bool NetworkLib::IsDisconnecting(const uint64_t id)
{
	Session* const session = findSession(id);
	if (session == nullptr)
	{
		return true;
	}
	const bool bDisconnecting = (session->mbDisconnect != 0);
	decIoCount(*session);
	return bDisconnecting;
}

bool NetworkLib::HoldSession(const uint64_t id)
{
	Session* const session = findSession(id);
	if (session == nullptr)
	{
		return false;
	}
	// IOCount에는 걸린 I/O도 섞여 있어 붙잡은 수를 따로 센다(오용 확인)
	InterlockedIncrement(&session->mHoldCnt);
	return true;
}

// 잘못 부르면 걸린 I/O가 있는 세션이 해제될 수 있어 알아챌 수 있으면 멈춘다
void NetworkLib::UnholdSession(const uint64_t id)
{
	const uint32_t idx = static_cast<uint32_t>(id);
	if (idx >= mSessions.size())
	{
		crashOnApiMisuse("범위 밖 세션 ID", id);
	}
	Session& session = mSessions[idx];
	// 붙잡은 동안 슬롯은 재사용되지 않는다
	if (session.mID != id)
	{
		crashOnApiMisuse("붙잡지 않은 세션", id);
	}
	if (InterlockedDecrement(&session.mHoldCnt) < 0)
	{
		crashOnApiMisuse("UnholdSession이 HoldSession보다 많음", id);
	}
	decIoCount(session);
}

// 수신 윈도우가 0이면 TCP는 끊지 않고 WSASend도 끝나지 않는다 - 시간으로 끊는다
void NetworkLib::runSendStallWatch()
{
	SetThreadDescription(GetCurrentThread(), L"SendStallWatch");
	const int64_t limitTicks = static_cast<int64_t>(mConfig.SendStallSec) * mQpcFreq;

	while (WaitForSingleObject(mWatchStopEvent, 1000) == WAIT_TIMEOUT)
	{
		const int64_t now = getNowQPC();
		for (Session& session : mSessions)
		{
			if (!tryIncIoCount(session))
			{
				continue;
			}
			bool bStall = false;
			{
				std::lock_guard<std::mutex> sendLock(session.mSendLock);
				bStall = session.mbSendFlag && (now - session.mWsaSendQPC > limitTicks);
			}
			// 확인과 동시에 플래그를 세운다 - 그사이 다른 이유로 끊기면 두 통계에 잡힌다
			if (bStall && _InterlockedExchange(&session.mbDisconnect, 1) == 0)
			{
				InterlockedIncrement64(&mSendStallCnt);
				CancelIoEx(reinterpret_cast<HANDLE>(session.mSock), nullptr);
			}
			decIoCount(session);
		}
	}
}

void NetworkLib::stopSendStallWatch()
{
	if (!mWatchThread.joinable())
	{
		return;
	}
	SetEvent(mWatchStopEvent);
	mWatchThread.join();
	CloseHandle(mWatchStopEvent);
	mWatchStopEvent = nullptr;
}

// release를 먼저 읽어 세션 수가 음수로 나오지 않게
NetStat NetworkLib::GetStat() const
{
	NetStat stat;
	stat.ReleaseCnt = mReleaseCnt;
	stat.AcceptCnt = mAcceptCnt;
	stat.OverflowCnt = mOverflowCnt;
	stat.SendStallCnt = mSendStallCnt;
	stat.SessionFullCnt = mSessionFullCnt;
	stat.BadPacketCnt = mBadPacketCnt;
	for (const UniquePtr<WorkerCounter>& counter : mWorkerCounters)
	{
		stat.RecvPacketCnt += counter->RecvPacketCnt;
		stat.SendPacketCnt += counter->SendPacketCnt;
		stat.RecvCompleteCnt += counter->RecvCompleteCnt;
		stat.SendCompleteCnt += counter->SendCompleteCnt;
		stat.SendBytes += counter->SendBytes;
		stat.RecvBytes += counter->RecvBytes;
		stat.GqcsCallCnt += counter->GqcsCallCnt;
		stat.IocpCompleteCnt += counter->IocpCompleteCnt;
		stat.SendSyncCnt += counter->SendSyncCnt;
		stat.SendPendingCnt += counter->SendPendingCnt;
		stat.SendSyncTicks += counter->SendSyncTicks;
		stat.SendPendingTicks += counter->SendPendingTicks;
		stat.RecvSyncCnt += counter->RecvSyncCnt;
		stat.RecvPendingCnt += counter->RecvPendingCnt;
		stat.RecvSyncTicks += counter->RecvSyncTicks;
		stat.RecvPendingTicks += counter->RecvPendingTicks;
		stat.SendWaitTicks += counter->SendWaitTicks;
		stat.SkipYieldCnt += counter->SkipYieldCnt;
	}
	return stat;
}

// 꺼낸 슬롯은 해제 표시가 서 있어 아무도 잡지 못한다 - 표시는 수락이 지운다
Session* NetworkLib::allocSession()
{
	std::lock_guard<std::mutex> freeLock(mFreeLock);
	if (mFreeIdx.empty())
	{
		return nullptr;
	}
	const int32_t idx = mFreeIdx.back();
	mFreeIdx.pop_back();

	Session& session = mSessions[idx];
	const uint32_t gen = static_cast<uint32_t>(session.mID >> 32) + 1;
	session.mID = (static_cast<uint64_t>(gen) << 32) | static_cast<uint32_t>(idx);
	return &session;
}

void NetworkLib::freeSession(const Session& session)
{
	std::lock_guard<std::mutex> freeLock(mFreeLock);
	mFreeIdx.push_back(session.mIdx);
}

void NetworkLib::postReleasePQCS(Session& session)
{
	// 0일 때 해제 표시를 세운 한 스레드만 해제 작업을 넣는다
	if (CAS(&session.mIoCount, RELEASE_FLAG, 0) != 0)
	{
		return;
	}
	MemSet(static_cast<OVERLAPPED*>(&session.mReleaseOv), 0, sizeof(OVERLAPPED));
	session.mReleaseOv.Type = eIoType::Release;
	if (!PostQueuedCompletionStatus(mIOCP, 0, reinterpret_cast<ULONG_PTR>(&session), &session.mReleaseOv))
	{
		// 그 자리에서 해제하면 안 된다 - 컨텐츠 락 안일 수 있다
		crashOnIocpFailure("PQCS(해제 작업)", GetLastError());
	}
}

bool NetworkLib::tryIncIoCount(Session& session)
{
	int64_t count = _InterlockedIncrement64(&session.mIoCount);
	// 해제 표시가 서 있으면 실패 - 올린 값은 수락이 1로 덮어쓰므로 되돌리지 않는다
	if (count & RELEASE_FLAG)
	{
		return false;
	}
	return true;
}

// 슬롯 번호만으로 찾으면 재사용된 슬롯의 다른 클라를 잡는다 - 카운트를 올린 뒤 ID를 비교한다
Session* NetworkLib::findSession(const uint64_t id)
{
	const uint32_t idx = static_cast<uint32_t>(id);
	if (idx >= mSessions.size())
	{
		return nullptr;
	}
	Session& session = mSessions[idx];
	if (!tryIncIoCount(session))
	{
		return nullptr;
	}
	if (id != session.mID)
	{
		decIoCount(session);
		return nullptr;
	}
	return &session;
}

void NetworkLib::handleCompletion(MyOverlapped& ov, Session* session, const BOOL bOk, const DWORD transferred)
{
	ProfileScope completeScope("Complete");
	switch (ov.Type)
	{
	case eIoType::Accept:
		onAcceptComplete(static_cast<AcceptOv&>(ov), bOk);
		break;
	case eIoType::Recv:
		Assert(session != nullptr, "수신 완료의 완료 키가 nullptr");
		onRecvComplete(*session, bOk, transferred);
		break;
	case eIoType::Send:
		Assert(session != nullptr, "송신 완료의 완료 키가 nullptr");
		onSendComplete(*session, bOk, transferred);
		break;
	case eIoType::Release:
		Assert(session != nullptr, "해제 작업의 완료 키가 nullptr");
		releaseSession(*session);
		break;
	case eIoType::RecvContinue:
		Assert(session != nullptr, "수신 다시 걸기의 완료 키가 nullptr");
		postRecv(*session);
		decIoCount(*session);
		break;
	default:
		Assert(false, "알 수 없는 완료 종류");
		break;
	}
}

void NetworkLib::runWorkerLoopGQCS(const int workerIdx)
{
	tWorkerIdx = workerIdx;
	tWorkerOwner = this;
	tlsSendTargets.reserve(mSessions.size());
	while (true)
	{
		DWORD transferred = 0;
		ULONG_PTR key = 0;
		OVERLAPPED* overlapped = nullptr;
		BOOL bOk = FALSE;
		DWORD err = 0;

		// 소멸자의 기록 코드가 덮어쓰기 전에 읽는다
		{
			ProfileScope gqcsScope("GQCS");
			bOk = GetQueuedCompletionStatus(mIOCP, &transferred, &key, &overlapped, INFINITE);
			if (!bOk)
			{
				err = GetLastError();
			}
		}
		AddSingleWriter(mWorkerCounters[tWorkerIdx]->GqcsCallCnt, 1);
		AddSingleWriter(mWorkerCounters[tWorkerIdx]->IocpCompleteCnt, 1);

		if (overlapped == nullptr)
		{
			// TRUE면 종료 신호, FALSE면 IOCP 자체 오류
			if (!bOk)
			{
				crashOnIocpFailure("GQCS", err);
			}
			break;
		}

		// 리슨 소켓은 키 0
		handleCompletion(*static_cast<MyOverlapped*>(overlapped), reinterpret_cast<Session*>(key), bOk, transferred);
		flushSends();
	}
}

// GQCSEx는 완료마다 성공/실패를 주지 않아 Internal을 본다
// 종료 신호를 여러 개 꺼낼 수 있다 - 하나만 내 것이고 나머지는 다시 넣는다
void NetworkLib::runWorkerLoopGqcsEx(const int workerIdx)
{
	tWorkerIdx = workerIdx;
	tWorkerOwner = this;
	tlsSendTargets.reserve(mSessions.size());
	std::vector<OVERLAPPED_ENTRY> entries(mConfig.GqcsBatch);
	while (true)
	{
		ULONG count = 0;
		BOOL bOk = FALSE;
		DWORD err = 0;

		{
			ProfileScope gqcsScope("GQCS");
			bOk = GetQueuedCompletionStatusEx(mIOCP, entries.data(), mConfig.GqcsBatch, &count, INFINITE, FALSE);
			if (!bOk)
			{
				err = GetLastError();
			}
		}
		if (!bOk)
		{
			crashOnIocpFailure("GQCSEx", err);
			break;
		}
		AddSingleWriter(mWorkerCounters[tWorkerIdx]->GqcsCallCnt, 1);
		AddSingleWriter(mWorkerCounters[tWorkerIdx]->IocpCompleteCnt, count);

		bool bQuit = false;
		for (ULONG i = 0; i < count; ++i)
		{
			const OVERLAPPED_ENTRY& entry = entries[i];
			if (entry.lpOverlapped == nullptr)
			{
				if (bQuit && !PostQueuedCompletionStatus(mIOCP, 0, 0, nullptr))
				{
					crashOnIocpFailure("PQCS(종료 신호 전달)", GetLastError());
				}
				bQuit = true;
				continue; // 같이 꺼낸 다른 완료는 마저 처리한다 - 버리면 세션이 해제되지 않는다
			}

			// PQCS로 넣은 것은 OVERLAPPED가 0이라 성공으로 보인다
			const BOOL bIoOk = (static_cast<LONG>(entry.lpOverlapped->Internal) >= 0) ? TRUE : FALSE;
			handleCompletion(*static_cast<MyOverlapped*>(entry.lpOverlapped), reinterpret_cast<Session*>(entry.lpCompletionKey), bIoOk, entry.dwNumberOfBytesTransferred);
		}
		flushSends(); // 종료 신호를 꺼냈어도 마저 보낸다
		if (bQuit)
		{
			break;
		}
	}
}
