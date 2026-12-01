#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include "Assert.h"

// 워커 밖 스레드라 라이브러리 Stop 전에 Stop한다. 함수 안에서는 내부 락을 쥐지 않는다(Stop을 기다리게 하지 않게)
class IntervalThread final
{
public:
	~IntervalThread()
	{
		Stop();
	}

	void Start(const int32_t intervalMs, std::function<void()> tick)
	{
		Assert(!mThread.joinable(), "IntervalThread::Start: 이미 시작함");
		mIntervalMs = intervalMs;
		mTick = std::move(tick);
		mbStopping = false;
		mThread = std::thread(&IntervalThread::run, this);
	}

	void Stop()
	{
		{
			std::lock_guard<std::mutex> lock(mLock);
			mbStopping = true;
		}
		mWake.notify_one();
		if (mThread.joinable())
		{
			mThread.join();
		}
	}

private:
	void run()
	{
		std::unique_lock<std::mutex> lock(mLock);
		while (!mbStopping)
		{
			// 가짜 깨어남이면 다시 기다린다 - 간격은 마감 시각 기준
			const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(mIntervalMs);
			while (!mbStopping && mWake.wait_until(lock, deadline) == std::cv_status::no_timeout)
			{
			}
			if (!mbStopping)
			{
				lock.unlock();
				mTick();
				lock.lock();
			}
		}
	}

	int32_t mIntervalMs = 1000;
	std::function<void()> mTick;
	std::mutex mLock;
	std::condition_variable mWake;
	bool mbStopping = false;
	std::thread mThread;
};
