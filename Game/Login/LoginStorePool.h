#pragma once
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>
#include "DbThread.h"
#include "Memory.h"
#include "RedisClient.h"

// DbConn·RedisClient는 한 번에 한 스레드만 쓴다
struct LoginStore
{
	DbConn Db;
	RedisClient Redis;
};

// 워커 수만큼 만들어 두고 요청마다 빌린다 - 워커만 빌리므로 정상이면 모자라지 않는다
class LoginStorePool final
{
public:
	LoginStorePool() = default;
	LoginStorePool(const LoginStorePool&) = delete;
	LoginStorePool& operator=(const LoginStorePool&) = delete;

	bool Connect(const int32_t count, const DbConfig& dbConfig, const RedisConfig& redisConfig, std::string* outError);
	DbConn& GetStartupDb();
	LoginStore* Take();
	void Return(LoginStore* store);

private:
	std::vector<UniquePtr<LoginStore>> mStores;
	std::vector<LoginStore*> mFree;
	std::mutex mLock;
};

class StoreLease final
{
public:
	explicit StoreLease(LoginStorePool* pool);
	~StoreLease();
	StoreLease(const StoreLease&) = delete;
	StoreLease& operator=(const StoreLease&) = delete;

	LoginStore* Get() const
	{
		return mStore;
	}

private:
	LoginStorePool* mPool;
	LoginStore* mStore;
};
