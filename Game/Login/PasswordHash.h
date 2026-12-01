#pragma once
#include <cstdint>
#include <string>

// 상태가 없어 여러 워커가 함께 불러도 된다
struct PasswordHashConfig
{
	std::string Pepper; // DB 밖의 서버 비밀. 출력하지 않는다
	uint64_t OpsLimit = 2;
	size_t MemLimit = 64ull << 20;
};

class PasswordHasher final
{
public:
	explicit PasswordHasher(const PasswordHashConfig& config);

	bool Hash(const std::string& password, std::string* outHash) const;
	bool Verify(const std::string& password, const std::string& hash) const;
	bool NeedsRehash(const std::string& hash) const;
	void VerifyDummy(const std::string& password) const; // 없는 아이디도 해시 한 번만큼 걸리게

private:
	void pepperPassword(const std::string& password, unsigned char* outMac) const;

	PasswordHashConfig mConfig;
	std::string mDummyHash;
};
