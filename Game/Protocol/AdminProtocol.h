#pragma once
#include <cstdint>
#include "GameProtocol.h"

// 운영 툴 ↔ 게임 서버의 운영자 포트 - 메모리와 DB를 함께 고쳐야 하는 차단·해제만
#pragma pack(push, 1)

enum class eAdminType : uint8_t
{
	LoginReq = 1,
	LoginRes = 2,
	BanReq = 5, // 3·4는 지운 명령 - 다시 쓰지 않는다
	BanRes = 6,
};

enum : int32_t
{
	ADMIN_KEY_LEN = 32,
	ADMIN_BAN_MINUTES_MAX = 60 * 24 * 365,
};

enum class eBanResult : uint8_t
{
	Ok = 0,
	NotFound = 1, // 계정 행은 첫 입장 때 생긴다 - 한 번도 입장하지 않은 아이디도 여기
	BadValue = 2,
	DbError = 3,
};

struct AdminLoginReq
{
	eAdminType Type;
	char Key[ADMIN_KEY_LEN];
};

struct AdminLoginRes
{
	eAdminType Type;
	uint8_t bOk;
};

struct AdminBanReq
{
	eAdminType Type;
	char AccountID[ACCOUNT_ID_LEN];
	int32_t Minutes; // 0이면 차단 해제. 차단하면 접속 중인 세션도 끊는다
};

struct AdminBanRes
{
	eAdminType Type;
	eBanResult Result;
	uint8_t bKicked;
};

#pragma pack(pop)
