#pragma once
#include <cstdint>
#include "PacketHeader.h"

// 모니터링 서버 프로토콜 - 라이브러리 헤더 + 첫 바이트 종류
// 보내는 쪽(MonitorAgent)과 보는 쪽(MonitorClient)이 같은 포트로 붙고, 첫 패킷으로 역할을 정한다
// 서버는 누적치를 보내고 모니터가 1초 값을 계산한다 - 표본이 늦거나 빠져도 값이 틀어지지 않게
#pragma pack(push, 1)

enum class eMonType : uint8_t
{
	AgentHello = 1,
	Sample = 2,
	Bye = 3,
	ViewerHello = 10,
	HelloRes = 11,
	ServerState = 12,
	Rate = 13,
	Event = 14,
	HistoryReq = 15,
	HistoryRes = 16,
};

enum class eServerKind : uint8_t
{
	Login = 1,
	Game = 2,
};

enum class eServerState : uint8_t
{
	Online = 1,
	NoResponse = 2, // 표본이 MON_NO_RESPONSE_SEC 넘게 오지 않음 - 죽었거나 멈췄거나 망이 끊김
	Stopped = 3,
};

enum : int32_t
{
	MON_KEY_LEN = 32,
	MON_NAME_LEN = 16,
	MON_EVENT_TEXT_LEN = 64,
	MON_CONTENT_CNT = 8,
	MON_NO_RESPONSE_SEC = 3,
	MON_HISTORY_ROWS = 32,
	MON_HISTORY_PACKETS = 4, // HistoryReq 하나에 보내는 최대 패킷 수 - 보는 쪽 송신 링(32KB)을 넘지 않게
};

// 칸 번호로만 쓰므로 이름 없는 상수 묶음
enum : int32_t
{
	RAW_PROC_CPU_100NS = 0,
	RAW_PRIVATE_BYTES,
	RAW_HANDLE_CNT,
	RAW_SYS_BUSY_100NS,
	RAW_SYS_TOTAL_100NS,
	RAW_SYS_AVAIL_MB,
	RAW_SESSION,
	RAW_ACCEPT,
	RAW_RECV_PACKET,
	RAW_SEND_PACKET,
	RAW_RECV_BYTES,
	RAW_SEND_BYTES,
	RAW_OVERFLOW,
	RAW_SEND_STALL,
	RAW_SESSION_FULL,
	RAW_BAD_HEADER,
	RAW_BAD_PACKET,
	RAW_CONTENT,
	RAW_CNT = RAW_CONTENT + MON_CONTENT_CNT,
};

enum : int32_t
{
	MON_PROC_CPU = 0,
	MON_MEM_MB,
	MON_HANDLES,
	MON_SYS_CPU_PCT,
	MON_SYS_AVAIL_MB,
	MON_SESSION,
	MON_ACCEPT_PS,
	MON_RECV_PACKET_PS,
	MON_SEND_PACKET_PS,
	MON_RECV_KB_PS,
	MON_SEND_KB_PS,
	MON_OVERFLOW_PS,
	MON_SEND_STALL_PS,
	MON_SESSION_FULL_PS,
	MON_BAD_HEADER_PS,
	MON_BAD_PACKET_PS,
	MON_CONTENT,
	MON_VALUE_CNT = MON_CONTENT + MON_CONTENT_CNT,
};

constexpr const char* MON_VALUE_COLUMNS[MON_VALUE_CNT] = {
	"proc_cpu", "mem_mb", "handles", "sys_cpu_pct", "sys_avail_mb", "session",
	"accept_ps", "recv_packet_ps", "send_packet_ps", "recv_kb_ps", "send_kb_ps",
	"overflow_ps", "send_stall_ps", "session_full_ps", "bad_header_ps", "bad_packet_ps",
	"c0", "c1", "c2", "c3", "c4", "c5", "c6", "c7",
};

constexpr const char* MON_LOGIN_CONTENT_LABELS[MON_CONTENT_CNT] = {
	"로그인성공/s", "로그인실패/s", "가입/s", "처리중워커", "키쌍", "키쌍부족끊김/s", "요청기한끊김/s", "확인시간초과/s",
};
constexpr const char* MON_GAME_CONTENT_LABELS[MON_CONTENT_CNT] = {
	"입장한 계정", "방인원", "채팅/s", "DB대기", "DB실패/s", "입장기한끊김/s", "입장확인실패/s", "입장거절/s",
};
constexpr uint32_t MON_LOGIN_GAUGE_MASK = (1u << 3) | (1u << 4);
constexpr uint32_t MON_GAME_GAUGE_MASK = (1u << 0) | (1u << 1) | (1u << 3);

inline bool IsMonContentGauge(const eServerKind kind, const int32_t slot)
{
	const uint32_t mask = (kind == eServerKind::Login) ? MON_LOGIN_GAUGE_MASK : MON_GAME_GAUGE_MASK;
	return (mask & (1u << slot)) != 0;
}

// 영문·숫자·_·-만, 1–15자 - 모니터가 SQL에 그대로 넣는다
inline bool IsValidMonName(const char* name, const size_t len)
{
	if (len == 0 || len >= MON_NAME_LEN)
	{
		return false;
	}
	for (size_t i = 0; i < len; ++i)
	{
		const char c = name[i];
		const bool bOk = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
		if (!bOk)
		{
			return false;
		}
	}
	return true;
}

inline const char* GetMonContentLabel(const eServerKind kind, const int32_t slot)
{
	return (kind == eServerKind::Login) ? MON_LOGIN_CONTENT_LABELS[slot] : MON_GAME_CONTENT_LABELS[slot];
}

struct MonAgentHello
{
	eMonType Type;
	char Key[MON_KEY_LEN];
	char Name[MON_NAME_LEN];
	eServerKind Kind;
};

struct MonSample
{
	eMonType Type;
	int64_t UnixMs; // 행 시각 표시에만 쓴다. 여러 PC면 시간 동기화가 필요하다
	int64_t MonoMs; // 1초 값의 경과 시간은 단조 시각으로 - 벽시계가 건너뛰어도 값이 튀지 않게
	int64_t Raw[RAW_CNT];
};

struct MonBye
{
	eMonType Type;
};

struct MonViewerHello
{
	eMonType Type;
	char Key[MON_KEY_LEN];
};

struct MonHelloRes
{
	eMonType Type;
	uint8_t bOk;
};

struct MonServerState
{
	eMonType Type;
	char Name[MON_NAME_LEN];
	eServerKind Kind;
	eServerState State;
};

struct MonRateRow
{
	int64_t UnixSec;
	float Values[MON_VALUE_CNT];
};

struct MonRate
{
	eMonType Type;
	char Name[MON_NAME_LEN];
	MonRateRow Row;
};

struct MonEvent
{
	eMonType Type;
	char Name[MON_NAME_LEN];
	int64_t UnixMs;
	char Text[MON_EVENT_TEXT_LEN];
};

struct MonHistoryReq
{
	eMonType Type;
	uint32_t ReqID;
	char Name[MON_NAME_LEN];
	int64_t FromSec;
	int64_t ToSec;
	uint8_t bMinute;
};

struct MonHistoryRes
{
	eMonType Type;
	uint32_t ReqID;
	uint8_t RowCnt;
	uint8_t bLast;
	uint8_t bDbError;
	int64_t NextFromSec;
	MonRateRow Rows[MON_HISTORY_ROWS];
};

#pragma pack(pop)

static_assert(sizeof(MonSample) <= MAX_PAYLOAD_SIZE, "MonSample이 최대 페이로드보다 큼");
static_assert(sizeof(MonHistoryRes) <= MAX_PAYLOAD_SIZE, "MonHistoryRes가 최대 페이로드보다 큼");
// 32768 = 라이브러리 SEND_RING_SIZE - 클라는 라이브러리 헤더를 보지 않아 숫자로 적는다
