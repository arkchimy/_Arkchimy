#include <atomic>
#include <conio.h>
#include <cstdio>
#include <iostream>
#include <thread>
#include "EchoServer.h"
#include "CrashDump_lib.h" // EchoServer.h(WinSock2.h) 뒤에 - Windows.h를 먼저 끌어오면 재정의 오류가 난다

static void printProcessInfo(std::ostream& out)
{
	SYSTEMTIME now;
	GetLocalTime(&now);
	PROCESS_MEMORY_COUNTERS_EX memory{};
	GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
	DWORD handleCnt = 0;
	GetProcessHandleCount(GetCurrentProcess(), &handleCnt);

	char buf[96];
	snprintf(buf, sizeof(buf), "[%02u:%02u:%02u] 메모리=%lluMB 핸들=%lu ", now.wHour, now.wMinute, now.wSecond,
		static_cast<unsigned long long>(memory.PrivateUsage / (1024 * 1024)), handleCnt);
	out << buf;
}

// std::endl로 바로 내보낸다 - 강제 종료돼도 줄이 남게
static void runMonitorLoop(const EchoServer& server, const std::atomic<bool>& bMonitorRunning)
{
	while (bMonitorRunning)
	{
		Sleep(1000);
		printProcessInfo(std::cout);
		std::cout << server << std::endl;
	}
}

int main()
{
	// 처리되지 않은 예외(Assert·__debugbreak 포함)면 덤프를 쓴다 - 프로세스 전체라 DLL 워커 스레드도 잡는다
	CDump dump;

	const WsadataRAII wsa;
	NetConfig config;
	NetError configError;
	if (!LoadNetConfig("server.cfg", &config, &configError))
	{
		fprintf(stderr, "[main] server.cfg를 읽지 못함 - 단계=%s 코드=%d\n", configError.Step != nullptr ? configError.Step : "?", configError.Code);
		const volatile NetError error = configError;
		__debugbreak();
		return 1;
	}
	EchoServer server(config.MaxSession);
	if (!server.Start(config))
	{
		// 멈추기 전에 이유를 남긴다 - 포트 사용 중(bind 10048) 같은 환경 문제를 덤프 없이 알 수 있게
		const NetError startError = server.GetNetError();
		fprintf(stderr, "[main] 서버 시작 실패 - 단계=%s 코드=%d\n", startError.Step != nullptr ? startError.Step : "?", startError.Code);
		// volatile - 쓰지 않는 값을 최적화가 지우지 않게(덤프에서 본다)
		const volatile NetError error = startError;
		__debugbreak();
		return 1;
	}

	std::atomic<bool> bMonitorRunning = true;
	std::thread monitorThread(runMonitorLoop, std::cref(server), std::cref(bMonitorRunning));

	while (server.IsRunning())
	{
		if (_kbhit())
		{
			const int key = _getch();
			if (key == 'q' || key == 'Q')
			{
				break;
			}
		}
		Sleep(100);
	}

	bMonitorRunning = false;
	monitorThread.join();

	// Stop이 남은 세션을 모두 끊으므로 세션 0 판정은 Stop 전의 값으로
	std::cout << "[main] 종료 전 ";
	printProcessInfo(std::cout);
	std::cout << server << std::endl;
	server.Stop();
	printf("[main] 종료 완료\n");
	return 0;
}
