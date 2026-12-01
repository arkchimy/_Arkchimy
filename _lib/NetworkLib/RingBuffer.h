#pragma once
#include <WinSock2.h>
#include <cstdint>
#include "Assert.h"
#include "Memory.h"

// 락은 쓰는 쪽이 건다
template <int32_t CAPACITY>
class RingBuffer
{
	static_assert(CAPACITY > 0, "링 크기는 0보다 커야 한다");

public:
	RingBuffer();
	RingBuffer(const RingBuffer&) = delete;
	RingBuffer& operator=(const RingBuffer&) = delete;

	// 공간이 부족하면 아무것도 넣지 않고 false
	bool Push(const char* src, const int32_t len)
	{
		if (CAPACITY - mUseSize < len)
		{
			return false;
		}

		int32_t firstLen = CAPACITY - mWrite;
		if (len < firstLen)
		{
			firstLen = len;
		}
		MemCpy(mBuffer + mWrite, src, firstLen);
		MemCpy(mBuffer, src + firstLen, len - firstLen);

		mWrite = (mWrite + len) % CAPACITY;
		mUseSize += len;
		return true;
	}

	// 꺼내지 않고 복사한다. 쌓인 양이 부족하면 false
	bool Peek(char* outBuffer, const int32_t len) const
	{
		Assert(outBuffer != nullptr, "RingBuffer::Peek: outBuffer가 nullptr");
		if (mUseSize < len)
		{
			return false;
		}

		int32_t firstLen = CAPACITY - mRead;
		if (len < firstLen)
		{
			firstLen = len;
		}
		MemCpy(outBuffer, mBuffer + mRead, firstLen);
		MemCpy(outBuffer + firstLen, mBuffer, len - firstLen);
		return true;
	}

	void Pop(const int32_t len)
	{
		Assert(0 <= len && len <= mUseSize, "RingBuffer: 쓴 양보다 많이 꺼냄");
		mRead = (mRead + len) % CAPACITY;
		mUseSize -= len;
	}

	int32_t GetUseSize() const
	{
		return mUseSize;
	}

	int32_t GetFreeSize() const
	{
		return CAPACITY - mUseSize;
	}

	// 끝에서 감기면 WSABUF 2개. 반환: 버퍼 수
	int32_t GetReadBufs(WSABUF* outBufs) const
	{
		Assert(outBufs != nullptr, "RingBuffer::GetReadBufs: outBufs가 nullptr");
		if (mUseSize == 0)
		{
			return 0;
		}

		int32_t firstLen = CAPACITY - mRead;
		if (mUseSize < firstLen)
		{
			firstLen = mUseSize;
		}
		// WSABUF가 char*만 받는다 - WSASend는 읽기만 한다
		outBufs[0].buf = const_cast<char*>(mBuffer + mRead);
		outBufs[0].len = firstLen;
		if (firstLen == mUseSize)
		{
			return 1;
		}

		outBufs[1].buf = const_cast<char*>(mBuffer);
		outBufs[1].len = mUseSize - firstLen;
		return 2;
	}

	int32_t GetWriteBufs(WSABUF* outBufs)
	{
		Assert(outBufs != nullptr, "RingBuffer::GetWriteBufs: outBufs가 nullptr");
		const int32_t freeSize = CAPACITY - mUseSize;
		if (freeSize == 0)
		{
			return 0;
		}

		int32_t firstLen = CAPACITY - mWrite;
		if (freeSize < firstLen)
		{
			firstLen = freeSize;
		}
		outBufs[0].buf = mBuffer + mWrite;
		outBufs[0].len = firstLen;
		if (firstLen == freeSize)
		{
			return 1;
		}

		outBufs[1].buf = mBuffer;
		outBufs[1].len = freeSize - firstLen;
		return 2;
	}

	void MoveWrite(const int32_t len)
	{
		Assert(0 <= len && len <= CAPACITY - mUseSize, "RingBuffer: 빈 공간보다 많이 씀");
		mWrite = (mWrite + len) % CAPACITY;
		mUseSize += len;
	}

	void Clear()
	{
		mRead = 0;
		mWrite = 0;
		mUseSize = 0;
	}

private:
	char mBuffer[CAPACITY]{}; 
	int32_t mRead;
	int32_t mWrite;
	int32_t mUseSize; // 가득 참과 빔을 구분하려고 칸을 비워 두지 않는다
};

template <int32_t CAPACITY>
inline RingBuffer<CAPACITY>::RingBuffer()
	: mRead(0)
	, mWrite(0)
	, mUseSize(0)
{
}
