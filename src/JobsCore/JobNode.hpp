#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include "JobsCore/CancellationToken.hpp"
#include "JobsCore/JobTypes.hpp"

struct JobNode
{
	std::atomic<JobStatus> status{JobStatus::Pending};
	// Starts at 1 so the node cannot be dispatched while dependencies are still being wired.
	std::atomic<uint32_t> remainingDeps{1};
	std::atomic<bool> hasCancelledDependency{false};

	JobLane lane = JobLane::Worker;
	const char* name = nullptr;
	CancellationToken cancelToken{};
	std::function<void()> work;

	std::mutex dependentsMutex;
	bool closedForDependents = false;
	bool countedInStats = false;
	std::vector<std::shared_ptr<JobNode>> dependents;

	[[nodiscard]] static bool isTerminal(JobStatus s) noexcept
	{
		return s == JobStatus::Completed || s == JobStatus::Cancelled;
	}
};
