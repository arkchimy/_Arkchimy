#pragma once
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include "LoginCrypto.h"
#include "Memory.h"

// 키 쌍 만들기는 수십 ms라 접속마다 하면 HelloServer 폭주에 워커가 막힌다 - 시작 때 미리 만든다
// 다 쓴 키는 돌려준 워커가 새로 만든다 - 풀 + 빌려 간 키는 늘 capacity개
// maxUseCnt = 1이면 접속마다 새 키 - 돌려 쓰면 같은 키를 받은 다른 연결에서 엿들은 요청을 다시 보낼 수 있다
// 꺼내기는 맨 앞, 돌려받은 키는 맨 뒤(큐) - 방금 끝난 연결의 키가 바로 다음 접속에 나가지 않게
class RsaKeyPool final
{
public:
	RsaKeyPool(const int32_t capacity, const int32_t maxUseCnt);
	RsaKeyPool(const RsaKeyPool&) = delete;
	RsaKeyPool& operator=(const RsaKeyPool&) = delete;

	bool Fill();

	// 비었으면 nullptr - 그 접속은 거절한다
	UniquePtr<RsaKey> Take(int32_t* outUseCnt);
	void Return(UniquePtr<RsaKey> key, const int32_t useCnt);
	// LoginServer::Shutdown이 Stop 전에 부른다 - 종료 중에는 새 키를 만들지 않는다
	void StopRefill();
	int32_t GetReadyCnt() const;
	int64_t GetFailCnt() const
	{
		return mFailCnt;
	}
	int64_t GetCreatedCnt() const
	{
		return mCreatedCnt;
	}

private:
	struct PooledKey
	{
		UniquePtr<RsaKey> Key;
		int32_t UseCnt = 0;
	};

	bool pushNewKey();

	const int32_t mCapacity;
	const int32_t mMaxUseCnt;
	std::deque<PooledKey> mReady;
	mutable std::mutex mLock;
	std::atomic<bool> mbRefillStopped = false;
	std::atomic<int64_t> mFailCnt = 0;
	std::atomic<int64_t> mCreatedCnt = 0;
};
