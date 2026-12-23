#pragma once

#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>

#include "HalcyonExport.hpp"
#include "JobsCore/JobHandle.hpp"

class JobRuntime;

enum class JobLane : uint8_t
{
	Worker = 0,
	Background = 1,
	MainThread = 2
};

struct HALCYON_API JobStats
{
	std::size_t workerThreads = 0;
	std::size_t backgroundThreads = 0;
	std::size_t pendingWorkerJobs = 0;
	std::size_t pendingBackgroundJobs = 0;
	std::size_t pendingMainThreadJobs = 0;
};

class HALCYON_API JobManager final
{
public:
	JobManager() = delete;

	static void init(JobRuntime& runtime);
	static void shutdown();
	static void destroy();

	[[nodiscard]] static bool isInitialized() noexcept;
	[[nodiscard]] static bool isShuttingDown() noexcept;

	static JobHandle submit(std::function<void()> work, JobLane lane = JobLane::Worker, const char* name = nullptr);

	static void wait(const JobHandle& handle);
	static void waitAll(std::span<const JobHandle> handles);

	static std::size_t pumpMainThread(std::chrono::microseconds budget = std::chrono::microseconds::max());

	template <typename Func>
	   requires(std::invocable<Func&, std::size_t, std::size_t> || std::invocable<Func&, std::size_t>)
	static void parallelFor(std::size_t count, Func&& body, std::size_t grainSize = 0, const char* name = nullptr)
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

	[[nodiscard]] static std::size_t workerCount() noexcept;
	[[nodiscard]] static std::size_t backgroundWorkerCount() noexcept;
	[[nodiscard]] static std::size_t totalWorkerCount() noexcept;

	[[nodiscard]] static int currentWorkerIndex() noexcept;
	[[nodiscard]] static int currentBackgroundWorkerIndex() noexcept;
	[[nodiscard]] static int currentWorkerSlot() noexcept;

	[[nodiscard]] static bool isMainThread() noexcept;
	[[nodiscard]] static bool isWorkerThread() noexcept;

	[[nodiscard]] static JobStats stats() noexcept;

private:
	static void parallelForRange(std::size_t count, std::size_t grainSize,
	                             const std::function<void(std::size_t begin, std::size_t end)>& body,
	                             const char* name = nullptr);
};
