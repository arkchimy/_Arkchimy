#pragma once
#include <cstdint>

struct GameRule
{
	// 접속한 뒤 이 시간 안에 입장하지 않으면 끊는다(0이면 끔) - 빈 연결이 세션 칸을 채우지 못하게
	int32_t EntryLimitSec = 60;
	// 입장한 뒤 이 시간 동안 아무것도 받지 못하면 끊는다(0이면 끔) - 상대가 사라져도 TCP는 보낼 것이 없으면 모른다
	int32_t IdleLimitSec = 30;
};
