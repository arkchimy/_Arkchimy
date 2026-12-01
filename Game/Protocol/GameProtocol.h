#pragma once
#include <cstddef>
#include <cstdint>

// 게임 서버 프로토콜 - 서버와 클라가 같이 쓴다
// Hello·Challenge만 평문 - 아직 키를 쓸 수 없는 단계
// 그 뒤는 모두 [PacketHead = type | SeqNumber](평문, AD) + 암호문 + 태그 16바이트
// 논스 = 방향 4바이트 + SeqNumber 8바이트. SeqNumber는 방향마다 시작값부터 메시지 하나에 1씩
// 시작값은 서버가 연결마다 만든 무작위 8바이트(Challenge) - 가로챈 패킷을 다른 연결에서 쓸 수 없다
// 받는 쪽: SeqNumber 확인(틀리면 풀지 않고 끊기) → 태그 확인 → type 분기
// 입장에 실패하면 이유와 상관없이 응답 없이 끊는다 - 그래서 LoginRes는 늘 Ok
enum class eGameType : uint16_t
{
	Hello = 1,
	Challenge = 2,
	LoginReq = 3,
	LoginRes = 4,
	ChatReq = 5,
	ChatNotify = 6,
	Heartbeat = 7,
};

enum : int32_t
{
	ACCOUNT_ID_LEN = 16,
	CHANNEL_TAG_LEN = 16,
	CHAT_TEXT_MAX = 200,
	HEARTBEAT_INTERVAL_SEC = 10, // 서버의 idleLimitSec은 이보다 커야 한다(main이 확인)
};

enum class eLoginResult : uint8_t
{
	Ok = 0,
	AuthFail = 1,
	Banned = 2,
	DbError = 3,
	// 같은 계정이 이미 입장해 있으면 기존 연결을 끊고 새 연결이 입장한다
};

// 구조체를 그대로 보내므로 서버·클라의 배치가 같게 패딩을 없앤다
#pragma pack(push, 1)
struct Hello
{
	eGameType Type;
	uint64_t AccountNo;
};

struct Challenge
{
	eGameType Type;
	uint64_t StartSeq;
};

// 태그 계산에 AD로 들어가 바꾸면 태그가 틀린다
struct PacketHead
{
	eGameType Type;
	uint64_t Seq;
};

struct LoginReqBody
{
	uint64_t AccountNo; // Hello의 AccountNo와 같아야 한다 - 평문 Hello의 값을 키로 한 번 더 확인한다
};

struct LoginResBody
{
	eLoginResult Result;
};

struct ChatNotifyBody
{
	char SenderID[ACCOUNT_ID_LEN];
	char Text[CHAT_TEXT_MAX];
};
#pragma pack(pop)

enum : int32_t
{
	PACKET_HEAD_LEN = sizeof(PacketHead),
	SEALED_OVERHEAD = PACKET_HEAD_LEN + CHANNEL_TAG_LEN,
	LOGIN_REQ_PACKET_LEN = SEALED_OVERHEAD + static_cast<int32_t>(sizeof(LoginReqBody)),
	LOGIN_RES_PACKET_LEN = SEALED_OVERHEAD + static_cast<int32_t>(sizeof(LoginResBody)),
};
static_assert(sizeof(Hello) == 10 && sizeof(Challenge) == 10, "Hello·Challenge는 같은 10바이트 - 서버가 받은 것보다 많이 보내지 않는다");
static_assert(SEALED_OVERHEAD + sizeof(ChatNotifyBody) <= 4096, "채팅 알림은 암호화 패킷으로도 패킷 하나(최대 페이로드 4096)에 들어가야 한다");
