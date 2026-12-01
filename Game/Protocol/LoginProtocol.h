#pragma once
#include <cstdint>
#include "GameProtocol.h"

// 접속하면 HelloServer → HelloClient(평문)로 임시 공개 키를 주고받고, 그 뒤는 모두 RSA로 잠그고 서명한다
enum class eLoginType : uint16_t
{
	HelloServer = 5,
	HelloClient = 6,
	RegisterReq = 1,
	RegisterRes = 2,
	AuthReq = 3,
	AuthRes = 4,
	AuthAck = 7, // 서버는 이것을 받으면 끊는다(안 오면 loginAckSec 뒤에)
};

enum : int32_t
{
	PASSWORD_MIN_LEN = 8,
	PASSWORD_MAX_LEN = 64,
	SESSION_KEY_LEN = 32,
	SESSION_KEY_TTL_SEC = 30,
};

enum class eRegisterResult : uint8_t
{
	Ok = 0,
	BadID = 1,
	BadPassword = 2,
	Exists = 3,
	ServerError = 4,
};

enum class eAuthResult : uint8_t
{
	Ok = 0,
	Fail = 1, // 아이디 없음과 비밀번호 틀림을 나누지 않는다
	ServerError = 2,
};

enum : int32_t
{
	RSA_KEY_BITS = 2048,
	RSA_MODULUS_LEN = 256, // e는 65537로 고정이라 n만 주고받는다
	RSA_SIGN_LEN = 256,
	RSA_MAX_PLAIN_LEN = 190, // OAEP(SHA-256)로 한 번에 잠글 수 있는 평문 = 256 - 2 × 32 - 2
	LOGIN_SEALED_LEN = RSA_MODULUS_LEN + RSA_SIGN_LEN,
	CHANNEL_KEY_LEN = 32,
};

#pragma pack(push, 1)
struct HelloServer
{
	eLoginType Type;
	uint8_t ClientPublicKey[RSA_MODULUS_LEN];
};

struct HelloClient
{
	eLoginType Type;
	uint8_t ServerPublicKey[RSA_MODULUS_LEN];
	// 서버 고정 키로 [서버 임시 공개 키 | 클라 임시 공개 키]에 서명 - 클라가 진짜 서버인지 확인한다
	uint8_t Signature[RSA_SIGN_LEN];
};

struct RegisterReq
{
	eLoginType Type;
	char AccountID[ACCOUNT_ID_LEN];
	char Password[PASSWORD_MAX_LEN + 1];
};

struct RegisterRes
{
	eLoginType Type;
	eRegisterResult Result;
};

struct AuthReq
{
	eLoginType Type;
	char AccountID[ACCOUNT_ID_LEN];
	char Password[PASSWORD_MAX_LEN + 1];
};

struct AuthRes
{
	eLoginType Type;
	eAuthResult Result;
	uint64_t AccountNo;
	uint8_t SessionKey[SESSION_KEY_LEN]; // 게임 서버와의 비밀 - 게임 연결로는 보내지 않는다
};

struct AuthAck
{
	eLoginType Type; // 내용 없음 - 다른 메시지처럼 잠그고 서명한다(끼워 넣은 확인으로 끊기지 않게)
};
#pragma pack(pop)

// 키를 나눈 뒤의 메시지는 RSA 한 번에 잠근다
static_assert(sizeof(RegisterReq) <= RSA_MAX_PLAIN_LEN && sizeof(RegisterRes) <= RSA_MAX_PLAIN_LEN, "가입 요청·응답이 RSA 한 번에 들어가야 한다");
static_assert(sizeof(AuthReq) <= RSA_MAX_PLAIN_LEN && sizeof(AuthRes) <= RSA_MAX_PLAIN_LEN, "로그인 요청·응답이 RSA 한 번에 들어가야 한다");
