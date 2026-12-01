#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "MonitorProtocol.h"

class DbConn;

struct MonAgentRows
{
	std::string Name;
	std::vector<MonRateRow> Rows;
};

struct MonEventRow
{
	std::string Name;
	int64_t UnixMs = 0;
	std::string Text;
};

struct MonSaveBatch
{
	std::vector<MonAgentRows> Agents;
	std::vector<MonEventRow> Events;
	bool bRetention = false;
};

class MonitorDB final
{
public:
	static bool Prepare(DbConn& conn, std::string* outError);
	// 요약을 원본에서 다시 계산한다 - 늦게 온 표본이 다음 묶음에 들어가도 그 분의 요약이 틀어지지 않는다
	static void MakeSaveSQL(const MonSaveBatch& batch, const int64_t nowSec, std::vector<std::string>* outStatements);
	static bool QueryHistory(DbConn& conn, const std::string& name, const int64_t fromSec, const int64_t toSec, const bool bMinute,
		const int32_t limit, std::vector<MonRateRow>* outRows);
	// SQL에 그대로 넣으므로 영문·숫자·_·-만
	static bool IsValidName(const std::string& name);
};
