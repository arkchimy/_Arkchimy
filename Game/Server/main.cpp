#include <atomic>
#include <conio.h>
#include <cstdio>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include "GameServer.h"
#include "AdminServer.h"
#include "CrashDump_lib.h" // GameServer.h(WinSock2.h) 뒤에 - Windows.h를 먼저 끌어오면 재정의 오류가 난다
#include "DbThread.h"
#include "GameDB.h"
#include "GameRule.h"
#include "MonitorAgent.h"
#include "ParserLib.h"
#include "RedisClient.h"
#include "SessionAuth.h"

static bool loadGameRule(const char* path, GameRule* outRule)
{
	utility::stDebug debug;
	const std::unique_ptr<utility::Parser> parser = utility::Parser::CreateParser(path, debug);
	if (parser == nullptr)
	{
		fprintf(stderr, "[main] %s를 읽지 못함 err=%d key=%s\n", path, debug.err, debug.lastKey.c_str());
		return false;
	}
	GameRule& rule = *outRule;
	parser->Get("entryLimitSec", rule.EntryLimitSec);
	if (rule.EntryLimitSec < 0 || rule.EntryLimitSec > 3600)
	{
		fprintf(stderr, "[main] 규칙 범위 오류 - entryLimitSec 0~3600\n");
		return false;
	}
	parser->Get("idleLimitSec", rule.IdleLimitSec);
	if (rule.IdleLimitSec < 0 || rule.IdleLimitSec > 3600 || (rule.IdleLimitSec > 0 && rule.IdleLimitSec <= HEARTBEAT_INTERVAL_SEC))
	{
		fprintf(stderr, "[main] 규칙 범위 오류 - idleLimitSec 0(끔) 또는 %d초 초과~3600(클라 하트비트 간격보다 길게)\n", HEARTBEAT_INTERVAL_SEC);
		return false;
	}
	printf("[main] 규칙: 입장 기한 %d초, 입장 뒤 유휴 기한 %d초(하트비트 %d초마다)\n", rule.EntryLimitSec, rule.IdleLimitSec, HEARTBEAT_INTERVAL_SEC);
	return true;
}
// 비밀번호는 출력하지 않는다
static bool loadDbConfig(const char* path, DbConfig* outConfig, RedisConfig* outRedis, std::string* outAdminKey)
{
	Assert(outConfig != nullptr && outRedis != nullptr && outAdminKey != nullptr, "loadDbConfig: out 매개변수가 null");
	utility::stDebug debug;
	const std::unique_ptr<utility::Parser> parser = utility::Parser::CreateParser(path, debug);
	if (parser == nullptr)
	{
		fprintf(stderr, "[main] %s를 읽지 못함 err=%d - db.cfg.example을 복사해 값을 채운다\n", path, debug.err);
		return false;
	}
	DbConfig& config = *outConfig;
	if (!parser->Get("host", config.Host) || !parser->Get("port", config.Port) || !parser->Get("user", config.User)
		|| !parser->Get("password", config.Password) || !parser->Get("database", config.Database))
	{
		fprintf(stderr, "[main] %s에 host·port·user·password·database가 모두 있어야 한다\n", path);
		return false;
	}
	if (!LoadRedisConfig(*parser, outRedis))
	{
		fprintf(stderr, "[main] %s에 redisHost·redisPort·redisPassword가 있어야 한다(db.cfg.example 참고)\n", path);
		return false;
	}
	printf("[main] DB: %s@%s:%d/%s, Redis: %s:%d\n", config.User.c_str(), config.Host.c_str(), config.Port, config.Database.c_str(),
		outRedis->Host.c_str(), outRedis->Port);
	parser->Get("adminKey", *outAdminKey);
	if (outAdminKey->size() >= ADMIN_KEY_LEN)
	{
		fprintf(stderr, "[main] adminKey는 %d바이트 미만이어야 한다\n", ADMIN_KEY_LEN);
		return false;
	}
	return true;
}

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

static void fillSample(const GameServer& server, MonSample* outSample)
{
	Assert(outSample != nullptr, "fillSample: outSample이 nullptr");
	MonSample& sample = *outSample;
	MonitorAgent::FillProcessValues(&sample);
	MonitorAgent::FillNetValues(server.GetStat(), server.GetSessionCnt(), &sample);
	sample.Raw[RAW_BAD_PACKET] = server.GetBadPacketCnt();
	int64_t* const content = &sample.Raw[RAW_CONTENT];
	content[0] = server.GetOnlineCnt();
	content[1] = server.GetRoomMemberCnt();
	content[2] = server.GetChatCnt();
	content[3] = server.GetDbPendingCnt();
	content[4] = server.GetDbFailCnt();
	content[5] = server.GetEntryTimeoutCnt();
	content[6] = server.GetEntryAuthFailCnt();
	content[7] = server.GetEntryRejectCnt();
}

// std::endl로 바로 내보낸다 - 강제 종료돼도 줄이 남게
static void runMonitorLoop(const GameServer& server, MonitorAgent* agent, const std::atomic<bool>& bMonitorRunning)
{
	while (bMonitorRunning)
	{
		Sleep(1000);
		printProcessInfo(std::cout);
		std::cout << server << std::endl;
		MonSample sample{};
		fillSample(server, &sample);
		agent->Post(sample);
		agent->PrintLog();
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
		// 설정 파일은 밖에서 오는 값이라 멈추지 않고 알리고 끝낸다
		fprintf(stderr, "[main] server.cfg를 읽지 못함 - 단계=%s 코드=%d (실행 파일 옆이나 작업 폴더에 server.cfg가 있는지 확인)\n",
			configError.Step != nullptr ? configError.Step : "?", configError.Code);
		return 1;
	}
	printf("[main] 네트워크: 워커 %d, TCP_NODELAY %s\n", config.WorkerCnt, config.bTcpNoDelay ? "켬" : "끔(Nagle)");
	GameRule rule;
	if (!loadGameRule("server.cfg", &rule))
	{
		return 1;
	}
	if (!InitCrypto())
	{
		fprintf(stderr, "[main] libsodium 초기화 실패\n");
		return 1;
	}
	DbConfig dbConfig;
	RedisConfig redisConfig;
	std::string adminKey;
	if (!loadDbConfig("db.cfg", &dbConfig, &redisConfig, &adminKey))
	{
		return 1;
	}
	MonitorAgentConfig agentConfig;
	agentConfig.Name = "game";
	agentConfig.Kind = eServerKind::Game;
	if (!MonitorAgent::LoadConfig("server.cfg", "db.cfg", "monitorGameName", &agentConfig))
	{
		return 1;
	}
	int32_t adminPort = 0;
	{
		utility::stDebug debug;
		const std::unique_ptr<utility::Parser> parser = utility::Parser::CreateParser("server.cfg", debug);
		if (parser != nullptr)
		{
			parser->Get("adminPort", adminPort);
		}
	}
	DbThread dbThread;
	std::string dbError;
	if (!dbThread.Connect(dbConfig, &dbError) || !GameDB::Prepare(dbThread.GetStartupConn(), &dbError))
	{
		fprintf(stderr, "[main] DB 준비 실패 - %s\n", dbError.c_str());
		return 1;
	}
	printf("[main] DB 준비 완료\n");
	RedisClient redis; // 연결은 여기서, 쓰는 것은 DB 스레드만
	if (!redis.Connect(redisConfig, &dbError))
	{
		fprintf(stderr, "[main] Redis 연결 실패 - %s\n", dbError.c_str());
		return 1;
	}
	dbThread.StartThread();
	GameDB gameDB(&dbThread);

	GameServer server(config.MaxSession, rule, &gameDB, &redis);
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

	UniquePtr<AdminServer> admin;
	if (adminPort > 0 && adminPort <= UINT16_MAX && !adminKey.empty())
	{
		NetConfig adminConfig = config;
		adminConfig.Port = static_cast<USHORT>(adminPort);
		adminConfig.bLoopbackOnly = true;
		adminConfig.WorkerCnt = 1;
		adminConfig.SlotCnt = 1;
		adminConfig.MaxSession = 4;
		admin = MakeUnique<AdminServer>(&server, adminKey, adminConfig.MaxSession);
		if (!admin->StartAdmin(adminConfig))
		{
			const NetError error = admin->GetNetError();
			fprintf(stderr, "[main] 운영자 포트 %d 시작 실패 - 단계=%s 코드=%d\n", adminPort, error.Step != nullptr ? error.Step : "?", error.Code);
			admin.reset();
		}
		else
		{
			printf("[main] 운영자 포트 %d\n", adminPort);
		}
	}
	else
	{
		printf("[main] 운영자 포트 꺼짐(server.cfg adminPort, db.cfg adminKey)\n");
	}

	MonitorAgent agent;
	agent.Start(agentConfig);

	std::atomic<bool> bMonitorRunning = true;
	std::thread monitorThread(runMonitorLoop, std::cref(server), &agent, std::cref(bMonitorRunning));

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
	agent.Stop();

	// Stop이 남은 세션을 모두 끊으므로 세션 0 판정은 Stop 전의 값으로
	std::cout << "[main] 종료 전 ";
	printProcessInfo(std::cout);
	std::cout << server << std::endl;
	// 입장 기한 감시 → 새 패킷·운영 명령 막기 → DB 남은 일(결과는 아직 도는 운영자 서버로) → 라이브러리 Stop
	server.Shutdown();
	if (admin != nullptr)
	{
		admin->Shutdown();
	}
	printf("[main] 종료 완료\n");
	return 0;
}
