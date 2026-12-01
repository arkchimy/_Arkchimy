#pragma once
#include <cstdint>

// 에코 서버 프로토콜 - 종류는 payload 맨 앞에 컨텐츠가 넣는다(라이브러리는 길이로 자르기만)
enum class eEchoType : uint16_t
{
	EchoReq = 1,
	EchoRes = 2,
};

// 구조체를 그대로 보내므로 서버·클라의 배치가 같게 패딩을 없앤다
#pragma pack(push, 1)
struct EchoReq
{
	eEchoType Type;
	uint64_t Value;
};

struct EchoRes
{
	eEchoType Type;
	uint64_t Value;
};
#pragma pack(pop)

static_assert(sizeof(EchoReq) == 10, "종류 2 + 값 8, 패딩 없음");
static_assert(sizeof(EchoRes) == 10, "종류 2 + 값 8, 패딩 없음");
