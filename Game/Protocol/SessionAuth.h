#pragma once
#include <cstdint>
#include <string>
#include "LoginProtocol.h"

class ChannelCipher;

// ① Hello [type | AccountNo] → ② Challenge [type | SeqNumber 시작값] → ③ 입장 요청(암호화 패킷, 본문 = AccountNo)

bool InitCrypto();

void MakeEnterRequest(const uint8_t (&sessionKey)[SESSION_KEY_LEN], const uint64_t startSeq, const uint64_t accountNo, ChannelCipher* outCipher, std::string* outPacket);

bool OpenEnterRequest(const uint8_t (&sessionKey)[SESSION_KEY_LEN], const uint64_t startSeq, const uint64_t helloAccountNo,
	const char* packet, const size_t packetLen, ChannelCipher* outCipher);
