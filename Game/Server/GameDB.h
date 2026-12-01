#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "Memory.h"

class Account;
class DbConn;
class DbThread;

// 아이디는 X'16진수'로 넣는다 - 이스케이프 없이 어떤 바이트든 안전하다
class GameDB final
{
public:
	explicit GameDB(DbThread* dbThread);
	DbThread& GetThread();

	static bool Prepare(DbConn& conn, std::string* outError);
	static UniquePtr<Account> LoadOrCreate(DbConn& conn, const std::string& id);

	// 메모리를 바꾼 계정 락 안에서 - 같은 계정의 변경이 DB에도 바꾼 순서대로 들어간다
	void SaveBan(const std::string& id, const int64_t banUntil);

	// 읽지 않은 계정은 DB 스레드가 바로 실행한다 - 대기열 뒤로 넘기면 그사이 그 계정의 입장이 옛 값을 읽는다
	static std::string MakeBanSQL(const std::string& id, const int64_t banUntil);

	static std::string ToHexLiteral(const std::string& bytes);

private:
	DbThread* mDbThread;
};
