#pragma once
#include <cstdio>

// 디버그·릴리즈 모두 검사한다. 거짓이면 stderr에 남기고 __debugbreak로 멈춘다(덤프가 잡도록)

// 덤프에서 이 값을 보면 무엇이 깨졌는지 안다. 헤더의 inline 변수라 DLL과 exe가 각자 가진다
inline const char* volatile gAssertMessage = nullptr;

#define Assert(expr, message) \
	do \
	{ \
		if (!(expr)) \
		{ \
			gAssertMessage = (message); \
			fprintf(stderr, "[Assert] %s(%d): %s - %s\n", __FILE__, __LINE__, #expr, (message)); \
			__debugbreak(); \
		} \
	} while (false)
