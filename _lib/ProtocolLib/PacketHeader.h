#pragma once
#include <cstdint>

// 패킷 종류는 라이브러리가 모르도록 컨텐츠가 페이로드 안에 넣는다
#pragma pack(push, 1)
struct PacketHeader
{
	uint16_t Len;
};
#pragma pack(pop)
static_assert(sizeof(PacketHeader) == 2, "헤더는 패딩 없이 2바이트");

constexpr int32_t PACKET_HEADER_SIZE = sizeof(PacketHeader);
constexpr int32_t MAX_PAYLOAD_SIZE = 4096; // 넘으면 비정상 클라로 보고 끊는다
constexpr int32_t MAX_PACKET_SIZE = PACKET_HEADER_SIZE + MAX_PAYLOAD_SIZE;
