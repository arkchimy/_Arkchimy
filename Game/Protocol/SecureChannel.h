#pragma once
#include <cstdint>
#include <string>
#include "LoginProtocol.h"

// 게임 서버 ↔ 클라 암호화 패킷 - AES-256-GCM, 키는 로그인 서버가 준 세션 키
// SeqNumber는 방향마다 Challenge로 받은 시작값부터 1씩 - 적힌 값이 기대한 값이 아니면 풀지 않는다
// 방향 값이 달라 두 방향이 같은 SeqNumber를 써도 (키, 논스)가 겹치지 않는다
// 한 객체를 두 스레드가 동시에 쓰지 않는다 - SealPacket은 부르는 쪽이 락으로 묶고, OpenPacket은 한 스레드만
class ChannelCipher final
{
public:
	ChannelCipher() = default;
	// 복사하면 키·순번이 둘이 되어 같은 (키, 논스)로 두 번 암호화한다
	ChannelCipher(const ChannelCipher&) = delete;
	ChannelCipher& operator=(const ChannelCipher&) = delete;
	~ChannelCipher();

	void SetKey(const uint8_t (&key)[CHANNEL_KEY_LEN], const bool bServer, const uint64_t startSeq);
	void Clear();
	bool IsReady() const;

	void SealPacket(const eGameType type, const void* body, const size_t bodyLen, std::string* outPacket);
	bool OpenPacket(const void* packet, const size_t packetLen, eGameType* outType, std::string* outBody);

private:
	void* mKey = nullptr; // 헤더에 Windows.h를 넣지 않으려고 void*
	uint32_t mTxDirection = 0;
	uint32_t mRxDirection = 0;
	uint64_t mTxSeq = 0;
	uint64_t mRxSeq = 0;
};

uint64_t MakeStartSeq();

bool HexToBytes(const std::string& hex, uint8_t* outBytes, const size_t size);
