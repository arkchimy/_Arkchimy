#pragma once
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "NetworkLib.h"
#include "IntervalThread.h"
#include "MonitorDB.h"
#include "MonitorProtocol.h"

class DbThread;
class DbConn;

// 모니터링 서버 - 같은 라이브러리 위의 세 번째 서버
// 한 포트에 보내는 쪽(MonitorAgent)과 보는 쪽(MonitorClient)이 붙고, 첫 패킷의 키로 역할을 정한다
// 락은 mLock 하나 - 보는 쪽으로 보내기도 그 안에서 해 순서를 지킨다. DB 대기열 락은 그 안쪽
// 락 안에서는 printf하지 않는다 - 콘솔 선택으로 출력이 멈추면 mLock을 쥔 채 워커·DB 스레드가 함께 선다
class MonitorServer final : public NetworkLib
{
public:
	MonitorServer(const std::string& key, const int32_t maxSession, DbThread* db);
	~MonitorServer() override;

	bool StartMonitor(const NetConfig& config);
	void Shutdown();

protected:
	void OnAccept(const uint64_t id, const SOCKADDR_IN& remoteAddr) override;
	void OnRecv(const uint64_t id, const char* payload, const int32_t len) override;
	void OnRelease(const uint64_t id) override;

private:
	enum class eRole : uint8_t
	{
		None,
		Agent,
		Viewer,
	};

	struct Slot
	{
		uint64_t SessionID;
		ULONGLONG AcceptTick;
		eRole Role;
		int32_t AgentIdx;
		bool bHistoryBusy; // 기록 요청을 처리하는 중 또 오면 끊는다(송신 링을 넘기지 않게)
		char IP[16];
	};

	struct AgentState
	{
		std::string Name;
		eServerKind Kind;
		eServerState State;
		uint64_t SessionID;
		ULONGLONG LastSampleTick;
		bool bHasPrev;
		MonSample Prev;
		bool bHasLast;
		MonRateRow Last;
		std::deque<MonRateRow> Unsaved;
		bool bDropping;
	};

	struct HistoryJob
	{
		uint64_t SessionID;
		MonHistoryReq Req;
	};

	void onAgentHello(const uint64_t id, const char* payload, const int32_t len);
	void onSample(const uint64_t id, const char* payload, const int32_t len);
	void onBye(const uint64_t id);
	void onViewerHello(const uint64_t id, const char* payload, const int32_t len);
	void onHistoryReq(const uint64_t id, const char* payload, const int32_t len);
	void onTick();
	void saveOnDbThread(DbConn& conn, const std::shared_ptr<MonSaveBatch> batch);
	void historyOnDbThread(DbConn& conn, const HistoryJob job);

	// 아래는 mLock 안에서
	Slot& getSlot(const uint64_t id);
	int32_t findAgent(const std::string& name) const;
	void addEventLocked(const std::string& name, const std::string& text);
	void broadcastLocked(const char* data, const int32_t len);
	void sendStateLocked(const uint64_t viewerID, const AgentState& agent);
	void pushRowLocked(AgentState* agent, const MonRateRow& row);
	std::shared_ptr<MonSaveBatch> takeBatchLocked(const int64_t beforeSec);
	void returnBatchLocked(const MonSaveBatch& batch);

	const std::string mKey;
	DbThread* const mDb;
	std::mutex mLock;
	std::vector<Slot> mSlots;
	std::vector<UniquePtr<AgentState>> mAgents;
	std::deque<MonEvent> mRecentEvents;
	std::vector<MonEventRow> mUnsavedEvents;
	std::shared_ptr<MonSaveBatch> mInFlight;
	std::vector<std::string> mLogLines;
	ULONGLONG mNextFlushTick = 0;
	ULONGLONG mNextRetentionTick = 0;
	int64_t mSaveCnt = 0;
	int64_t mSaveFailCnt = 0;
	int64_t mDroppedRowCnt = 0;
	int64_t mDroppedEventCnt = 0;
	bool mbSaveFailing = false;
	bool mbShutdown = false;
	IntervalThread mTick;
};
