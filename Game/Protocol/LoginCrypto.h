#pragma once
#include <cstdint>
#include <mutex>
#include <string>
#include "LoginProtocol.h"
#include "Memory.h"

// 로그인 구간 암호화 - RSA 2048만, Windows CNG로 계산
// 서버 고정 키(서명만, 공개 키는 클라에 박혀 있음), 서버 임시 키·클라 임시 키(접속마다 새로)

// 같은 키를 여러 스레드가 써도 되게 키마다 락 - CNG 문서에 동시 사용 보장이 없다. 예외: Sign은 락 없이(cpp 참고)
class RsaKey final
{
public:
	RsaKey() = default;
	RsaKey(const RsaKey&) = delete; // 핸들이 둘이 되면 한쪽이 지운 뒤 다른 쪽이 쓴다
	RsaKey& operator=(const RsaKey&) = delete;
	~RsaKey();

	bool Generate();
	bool ImportPublic(const uint8_t (&modulus)[RSA_MODULUS_LEN]);
	bool ImportPrivateBlob(const std::string& blob);
	bool ExportPublic(uint8_t (&outModulus)[RSA_MODULUS_LEN]) const;
	bool ExportPrivateBlob(std::string* outBlob) const;
	void Clear();
	bool IsReady() const;

	bool Lock(const void* plain, const size_t plainLen, uint8_t (&outLocked)[RSA_MODULUS_LEN]) const;
	bool Unlock(const uint8_t (&locked)[RSA_MODULUS_LEN], std::string* outPlain) const;
	bool Sign(const void* message, const size_t messageLen, uint8_t (&outSign)[RSA_SIGN_LEN]) const;
	bool Verify(const void* message, const size_t messageLen, const uint8_t (&sign)[RSA_SIGN_LEN]) const;

private:
	void* mKey = nullptr; // BCRYPT_KEY_HANDLE - 헤더에서 Windows.h를 끌어오지 않으려고
	mutable std::mutex mLock;
};

// 로그인 연결 하나의 암호 상태
// ① 클라 → HelloServer(클라 임시 공개 키)
// ② 서버 → HelloClient(서버 임시 공개 키 + 서버 고정 키로 [서버 임시 공개 키 | 클라 임시 공개 키]에 서명)
// ③ 클라가 박아 둔 서버 고정 공개 키로 서명 확인
// ④ 요청 = 서버 임시 공개 키로 잠금 + 클라 임시 비밀 키로 [잠근 요청 | 요청 번호]에 서명
// ⑤ 응답 = 클라 임시 공개 키로 잠금 + 서버 고정 키로 [잠근 응답 | 클라 임시 공개 키 | 응답 번호]에 서명
// 번호는 방향마다 0부터 - 같은 연결에서 예전 요청·응답을 다시 보내면 서명이 맞지 않는다
// Seal과 Open은 서로 다른 스레드가 동시에 해도 된다. 같은 방향을 두 스레드가 동시에 하지 않는다
class LoginChannel final
{
public:
	LoginChannel() = default;
	LoginChannel(const LoginChannel&) = delete;
	LoginChannel& operator=(const LoginChannel&) = delete;

	bool StartClient(HelloServer* outHello);
	bool FinishClient(const HelloClient& hello, const uint8_t (&serverSignPublicKey)[RSA_MODULUS_LEN]);
	// signKey는 이 객체가 Clear될 때까지 살아 있어야 한다
	bool AcceptClient(const HelloServer& hello, const RsaKey* signKey, UniquePtr<RsaKey> serverKey, HelloClient* outHello);

	bool Seal(const void* plain, const size_t plainLen, std::string* outPacket);
	bool Open(const void* packet, const size_t packetLen, std::string* outPlain);
	bool IsReady() const;
	void Clear();
	UniquePtr<RsaKey> ReleaseMine();

private:
	void makeSignedMessage(const uint8_t (&locked)[RSA_MODULUS_LEN], const uint64_t seq, const bool bFromServer, std::string* outMessage) const;

	bool mbServer = false;
	UniquePtr<RsaKey> mMine;
	RsaKey mPeer;
	RsaKey mPinned;
	const RsaKey* mServerSign = nullptr;
	uint8_t mClientPublicKey[RSA_MODULUS_LEN] = {};
	uint64_t mTxSeq = 0;
	uint64_t mRxSeq = 0;
};
