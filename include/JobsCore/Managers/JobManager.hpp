#pragma once

#include <atomic>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <thread>

#include "HalcyonExport.hpp"
#include "JobsCore/JobDesc.hpp"
#include "JobsCore/JobHandle.hpp"
#include "JobsCore/JobTypes.hpp"

struct JobNode;
class JobRuntime;

class HALCYON_API JobManager final
{
public:
	explicit JobManager(JobRuntime& runtime);
	~JobManager();

	JobManager(const JobManager&) = delete;
	JobManager& operator=(const JobManager&) = delete;
	JobManager(JobManager&&) = delete;
	JobManager& operator=(JobManager&&) = delete;

	JobHandle submit(std::function<void()> work, const JobDesc& desc = {});
	JobHandle then(const JobHandle& dependency, std::function<void()> work, JobLane lane = JobLane::Worker,
	               const char* name = nullptr);

	void wait(const JobHandle& handle);
	void waitAll(std::span<const JobHandle> handles);

	std::size_t pumpMainThread(std::chrono::microseconds budget = std::chrono::microseconds::max());

	template <typename Func>
	   requires(std::invocable<Func&, std::size_t, std::size_t> || std::invocable<Func&, std::size_t>)
	void parallelFor(std::size_t count, Func&& body, std::size_t grainSize = 0, const char* name = nullptr)
	{
		if (count == 0) return;

		if constexpr (std::invocable<Func&, std::size_t, std::size_t>)
		{
			parallelForRange(count, grainSize, [&body](std::size_t begin, std::size_t end) { body(begin, end); }, name);
		}
		else
		{
			parallelForRange(
			    count, grainSize,
			    [&body](std::size_t begin, std::size_t end)
			    {
				    for (std::size_t index = begin; index < end; ++index) body(index);
			    },
			    name);
		}
	}

	[[nodiscard]] std::size_t workerCount() const noexcept;
	[[nodiscard]] std::size_t backgroundWorkerCount() const noexcept;
	[[nodiscard]] std::size_t totalWorkerCount() const noexcept;

	[[nodiscard]] int currentWorkerIndex() const noexcept;
	[[nodiscard]] int currentBackgroundWorkerIndex() const noexcept;
	[[nodiscard]] int currentWorkerSlot() const noexcept;

	[[nodiscard]] bool isMainThread() const noexcept;
	[[nodiscard]] bool isWorkerThread() const noexcept;
	[[nodiscard]] bool isShuttingDown() const noexcept;

	void shutdown();

private:
	void dispatchNode(const std::shared_ptr<JobNode>& node);
	void executeNode(const std::shared_ptr<JobNode>& node);
	void completeNode(const std::shared_ptr<JobNode>& node, JobStatus finalStatus);

	void parallelForRange(std::size_t count, std::size_t grainSize,
	                      const std::function<void(std::size_t begin, std::size_t end)>& body,
	                      const char* name = nullptr);

	JobRuntime& _runtime;
	std::thread::id _mainThreadId;
	std::atomic<bool> _shuttingDown{false};

	std::mutex _mainQueueMutex;
	std::deque<std::shared_ptr<JobNode>> _mainThreadQueue;
};
