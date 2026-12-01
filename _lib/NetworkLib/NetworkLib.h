#pragma once
#include <WinSock2.h>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>
#include "Memory.h"
#include "NetConfig.h"
#include "NetStat.h"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "Mswsock.lib")

class WsadataRAII
{
public:
	WsadataRAII();
	~WsadataRAII();
private:
	int32_t mErr = 0;
};

class Session;
struct MyOverlapped;
struct AcceptOv;
struct WorkerCounter;

// IOCP 네트워크 라이브러리 - 컨텐츠는 상속해 On* 콜백을 구현하고, 세션은 ID로만 다룬다
// 모든 콜백은 IOCP 워커 스레드에서 불린다
// 한 세션의 OnRecv는 순서대로, 동시에 불리지 않는다
// OnRelease는 그 세션의 마지막 콜백이다(붙잡힌 세션은 마지막 UnholdSession 뒤)
class NetworkLib
{
public:
	// 정의는 DLL에 둔다 - 암시적 생성자는 서버 쪽에서 Session 정의까지 요구한다
	NetworkLib(); 
	virtual ~NetworkLib();
	bool Start(const NetConfig& config);
	void Stop(); // 워커·콜백 안에서 부르면 자기 자신을 join해 멈춘다

	bool IsRunning() const // false면 종료 요청 - main이 Stop을 부른다
	{
		return mbRunning != 0;
	}
	NetStat GetStat() const;
	NetError GetNetError() const;
	int64_t GetSessionCnt() const;
	int64_t GetAcceptCnt() const;
	int64_t GetReleaseCnt() const;

	const NetConfig& GetConfig() const 
	{
		// Start가 고친 값 포함(IFS가 아닌 LSP가 있으면 skip이 꺼진다)
		return mConfig;
	}

	// 아무 스레드에서나. 링에 쌓고 워커가 모아 보낸다. 링이 가득 차면 끊고 OnRelease로 알린다
	// len이 범위를 넘으면 코드 실수로 보고 멈춘다
	void SendPacket(const uint64_t id, const char* payload, const int32_t len);
	void Disconnect(const uint64_t id); // 아무 스레드에서나. 걸린 I/O가 모두 끝나면 OnRelease

	// 워커 밖 스레드가 세션을 쓰는 동안 해제를 막는다 - 해제는 마지막 UnholdSession 뒤로 미뤄진다
	// 성공한 HoldSession마다 UnholdSession을 정확히 한 번. 빠뜨리면 Stop이 끝나지 않고, 더 부르면 멈춘다
	// 세션을 붙잡는 스레드는 Stop 전에 멈춘다
	bool HoldSession(const uint64_t id);
	void UnholdSession(const uint64_t id);
	// 끊는 중이거나 해제된 ID면 true. 힌트일 뿐 - false여도 곧 끊길 수 있다
	bool IsDisconnecting(const uint64_t id);

protected:
	// 첫 수신을 걸기 전. SendPacket 가능
	virtual void OnAccept(const uint64_t id, const SOCKADDR_IN& remoteAddr) = 0;
	// payload는 콜백 안에서만 유효
	virtual void OnRecv(const uint64_t id, const char* payload, const int32_t len) = 0;
	virtual void OnRelease(const uint64_t id) = 0;

private:
	bool initIOCP(const int workerCnt);
	void stopWorkers();
	void runWorkerLoopGQCS(const int workerIdx);
	void runWorkerLoopGqcsEx(const int workerIdx);
	void handleCompletion(MyOverlapped& ov, Session* session, const BOOL bOk, const DWORD transferred);
	bool postAccept(AcceptOv& ov);
	void onAcceptComplete(AcceptOv& ov, const BOOL bOk);
	void acceptSession(const SOCKET sock, const BOOL bOk, const SOCKADDR_IN& remoteAddr);
	Session* allocSession();
	void freeSession(const Session& session);
	void postReleasePQCS(Session& session);
	bool tryIncIoCount(Session& session); // 해제 표시가 서 있으면 실패(올린 값은 되돌리지 않는다)
	// ID로 찾아 카운트 +1. 끊겼거나 슬롯이 재사용됐으면 nullptr
	Session* findSession(const uint64_t id);
	// postRecv/postSend는 호출하는 쪽이 카운트를 잡고 있어야 한다 - 건 뒤 세션을 다시 읽는다
	void postRecv(Session& session);
	void onRecvComplete(Session& session, const BOOL bOk, const DWORD transferred);
	bool completeRecv(Session& session, const DWORD transferred);
	void postSend(Session& session);
	void onSendComplete(Session& session, const BOOL bOk, const DWORD transferred);
	void completeSend(Session& session, const DWORD transferred);
	void marshalToSendBuf(Session& session, const char* payload, const int32_t len);
	void addSendTarget(Session& session);
	void flushSends();
	// 워커 밖 스레드: 송신 권리를 잡고 워커에게 넘긴다
	bool requestSendToWorker(Session& session);
	void postRecvContinue(Session& session);
	// 카운트는 건드리지 않는다 - 호출하는 쪽이 잡고 있어야 한다
	void requestDisconnect(Session& session);
	// 0이면 해제 작업을 IOCP에 넣는다(그 자리에서 해제하지 않는다)
	void decIoCount(Session& session);
	void releaseSession(Session& session); // 워커에서만
	void runSendStallWatch();
	void stopSendStallWatch();
	void setNetError(const char* step, const int32_t code);

	SOCKET mListenSock = INVALID_SOCKET;
	HANDLE mIOCP = nullptr;
	std::vector<std::thread> mWorkers;
	NetConfig mConfig; // Start에서만 쓴다 - 워커가 락 없이 읽는다
	NetError mNetError;
	mutable std::mutex mNetErrorLock;

	std::vector<AcceptOv> mAcceptOvs;
	std::vector<Session> mSessions;
	std::vector<int32_t> mFreeIdx;
	std::mutex mFreeLock;
	std::mutex mStartStopLock; // Start/Stop 전체를 감싼다
	volatile LONG mbRunning = 0;
	volatile LONG mPendingAcceptCnt = 0;

	std::vector<UniquePtr<WorkerCounter>> mWorkerCounters;

	// 송신 정체 감시 - 워커가 밀려도 판정이 밀리지 않게 따로 둔다
	int64_t mQpcFreq = 0;
	std::thread mWatchThread;
	HANDLE mWatchStopEvent = nullptr;

	volatile LONG64 mAcceptCnt = 0;
	volatile LONG64 mReleaseCnt = 0;
	volatile LONG64 mOverflowCnt = 0;
	volatile LONG64 mSendStallCnt = 0;
	volatile LONG64 mSessionFullCnt = 0;
	volatile LONG64 mBadPacketCnt = 0;
};
