#pragma once

#include <atomic>
#include <functional>

#include "JobsCore/Managers/JobManager.hpp"

struct JobNode
{
	std::atomic<bool> done{false};
	JobLane lane = JobLane::Worker;
	const char* name = nullptr;
	std::function<void()> work;

	void finish() noexcept
	{
		work = nullptr;
		done.store(true, std::memory_order_release);
		done.notify_all();
	}
};
