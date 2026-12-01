#pragma once
#include <string>
#include "LoginProtocol.h"

// 접속해 임시 공개 키를 주고받고, RSA로 잠근 요청 하나를 보내 응답 하나를 받은 뒤 끊는다
// 블록 소켓. WSAStartup은 부르는 쪽이 이미 했어야 한다
struct LoginServerAddr
{
	std::string IP;
	int Port = 33002;
	uint8_t SignPublicKey[RSA_MODULUS_LEN] = {};
};

enum class eLoginCall : uint8_t
{
	Ok = 0,
	NoConnection,
	BadServer, // 가짜 서버(중간자)일 수 있어 비밀번호를 보내지 않았다
	Broken,
};

bool LoadServerPublicKey(const char* path, uint8_t (&outKey)[RSA_MODULUS_LEN]);

eLoginCall RequestRegister(const LoginServerAddr& addr, const std::string& accountID, const std::string& password, eRegisterResult* outResult);
eLoginCall RequestAuth(const LoginServerAddr& addr, const std::string& accountID, const std::string& password, AuthRes* outRes);

int RequestAuthRepeat(const LoginServerAddr& addr, const std::string& accountID, const std::string& password, const int count);
bool RequestAuthTampered(const LoginServerAddr& addr, const std::string& accountID, const std::string& password);

enum class eStateProbe : uint8_t
{
	AuthThenAck,
	AuthThenNothing,
	AuthThenAuth,
	RegisterTwice,
};
int32_t ProbeLoginState(const LoginServerAddr& addr, const std::string& accountID, const std::string& password, const eStateProbe probe);

struct LoginSignatureCheck
{
	bool bConnected = false;
	bool bTamperedHelloRejected = false;
	bool bOtherHelloRejected = false;
	bool bReplayRejected = false;
	bool bNextAccepted = false;
};
LoginSignatureCheck CheckLoginSignatures(const LoginServerAddr& addr, const std::string& accountID);
