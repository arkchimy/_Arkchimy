#pragma once
#include <mutex>
#include <string>
#include <unordered_map>
#include "Account.h"
#include "GameProtocol.h"
#include "Memory.h"

// 계정은 서버가 끝날 때까지 내리지 않는다 - Player가 계정 주소를 들고 있어도 된다
class AccountTable final
{
public:
	bool Has(const std::string& id);

	// 이미 입장해 있으면 접속 표시를 이 세션으로 바꾸고, 기존 세션 ID를 돌려준다 - 부르는 쪽이 끊는다
	eLoginResult Login(const std::string& id, const uint64_t sessionID, UniquePtr<Account> loaded, Account** outAccount, uint64_t* outReplacedSessionID);
	void Logout(const std::string& id, const uint64_t sessionID);
	Account* Find(const std::string& id);
	uint64_t GetOnlineSessionID(const std::string& id);
	int64_t GetOnlineCnt() const;
	int64_t GetAccountCnt() const;

private:
	mutable std::mutex mLock;
	// Account는 mutex가 있어 옮길 수 없고, Player가 주소를 들고 있어 주소가 바뀌면 안 된다
	std::unordered_map<std::string, UniquePtr<Account>> mAccounts;
	std::unordered_map<std::string, uint64_t> mOnline;
};
