#pragma once

#include <chrono>
#include <concepts>
#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <type_traits>
#include <utility>

#include "HalcyonExport.hpp"
#include "JobsCore/CancellationToken.hpp"
#include "JobsCore/JobDesc.hpp"
#include "JobsCore/JobFuture.hpp"
#include "JobsCore/JobHandle.hpp"
#include "JobsCore/JobTypes.hpp"

class JobRuntime;

class HALCYON_API JobManager final
{
public:
	JobManager() = delete;

	static void init(JobRuntime& runtime);
	static void shutdown();
	static void destroy();

	[[nodiscard]] static bool isInitialized() noexcept;
	[[nodiscard]] static bool isShuttingDown() noexcept;
	[[nodiscard]] static CancellationToken shutdownToken() noexcept;

	static JobHandle submit(std::function<void()> work, const JobDesc& desc = {});

	template <typename Func>
	   requires std::invocable<std::decay_t<Func>&>
	static auto submitAsync(Func&& work, const JobDesc& desc = {})
	    -> JobFuture<std::invoke_result_t<std::decay_t<Func>&>>
	{
		using DecayedFunc = std::decay_t<Func>;
		using ResultType = std::invoke_result_t<DecayedFunc&>;
		static_assert(!std::is_reference_v<ResultType>,
		              "JobManager::submitAsync does not support reference return types");

		auto futureState = std::make_shared<detail::JobFutureState<ResultType>>();
		auto sharedWork = std::make_shared<DecayedFunc>(std::forward<Func>(work));

		JobHandle handle = submit(
		    [futureState, sharedWork]()
		    {
			    if constexpr (std::is_void_v<ResultType>)
			    {
				    (*sharedWork)();
			    }
			    else
			    {
				    futureState->value.emplace((*sharedWork)());
			    }
		    },
		    desc);

		return JobFuture<ResultType>(std::move(handle), std::move(futureState));
	}

	static JobHandle then(const JobHandle& dependency, std::function<void()> work, JobLane lane = JobLane::Worker,
	                      const char* name = nullptr);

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

template <typename T>
inline void JobFuture<T>::wait() const
{
	if (_handle.valid()) JobManager::wait(_handle);
}
