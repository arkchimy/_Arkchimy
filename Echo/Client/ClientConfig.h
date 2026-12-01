#pragma once
#include <cstdint>
#include <string>

// 시험 클라 설정 - 역할별 세션 수를 바꿔 시험을 고른다
// 시험 1(잘린 패킷 조립): normalCnt = 640
// 시험 2(길이 범위 밖 헤더): normalCnt = 576, badHeaderCnt = 64
// 시험 3(세션 반납): normalCnt = 640, lifeMinSec = 30, lifeMaxSec = 60
// 송신 정체: normalCnt = 576, sendStallCnt = 64 (서버 sendBufZero = 1, sendStallSec = 3)
// 몰아 보내기: normalCnt = 64, burstCnt = 64 (서버 skipLoopLimit 0이면 끊김 재현, 3이면 끊기지 않아야 함)
struct ClientConfig
{
	std::string IP = "127.0.0.1";
	uint16_t Port = 0;
	int32_t NormalCnt = 0;
	int32_t BadHeaderCnt = 0;
	int32_t SendStallCnt = 0;
	int32_t BurstCnt = 0;
	int32_t LifeMinSec = 0;
	int32_t LifeMaxSec = 0;
};
