#include "JobsCore/Managers/JobManager.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <taskflow/algorithm/for_each.hpp>
#include <taskflow/taskflow.hpp>

#include "JobsCore/JobNode.hpp"
#include "JobsCore/JobRuntime.hpp"

#ifdef TRACY_ENABLE
#include <tracy/Tracy.hpp>
#endif

namespace
{
struct JobManagerState
{
	JobRuntime& runtime;
	std::thread::id mainThreadId;
	std::atomic<bool> shuttingDown{false};

	std::atomic<std::size_t> pendingWorkerJobs{0};
	std::atomic<std::size_t> pendingBackgroundJobs{0};
	std::atomic<std::size_t> pendingMainThreadJobs{0};

	std::mutex mainQueueMutex;
	std::deque<std::shared_ptr<JobNode>> mainThreadQueue;

	explicit JobManagerState(JobRuntime& rt) : runtime(rt), mainThreadId(std::this_thread::get_id()) {}
};

JobManagerState* gState = nullptr;

JobManagerState& requireState() noexcept
{
	if (!gState)
	{
		std::cerr << "JobManager: accessed before init() or after destroy()" << std::endl;
		std::abort();
	}
	return *gState;
}

std::atomic<std::size_t>& pendingCounterForLane(JobManagerState& state, JobLane lane) noexcept
{
	switch (lane)
	{
	case JobLane::Background:
		return state.pendingBackgroundJobs;
	case JobLane::MainThread:
		return state.pendingMainThreadJobs;
	case JobLane::Worker:
	default:
		return state.pendingWorkerJobs;
	}
}

void runNode(JobManagerState& state, JobNode& node)
{
	if (!state.shuttingDown.load(std::memory_order_acquire))
	{
#ifdef TRACY_ENABLE
		ZoneTransientN(zone, node.name ? node.name : "JobManager::job", true);
#endif
		node.work();
	}

	pendingCounterForLane(state, node.lane).fetch_sub(1, std::memory_order_relaxed);
	node.finish();
}
} // namespace

void JobManager::init(JobRuntime& runtime)
{
	if (gState)
	{
		std::cerr << "JobManager: init() called while already initialized" << std::endl;
		std::abort();
	}
	gState = new JobManagerState(runtime);
}

void JobManager::shutdown()
{
	if (!gState) return;

	if (gState->runtime.currentWorkerSlot() >= 0)
	{
		std::cerr << "JobManager: shutdown must be called outside worker threads" << std::endl;
		std::abort();
	}

	{
		std::lock_guard<std::mutex> lock(gState->mainQueueMutex);
		gState->shuttingDown.store(true, std::memory_order_release);
	}

	gState->runtime.waitForAll();

	std::deque<std::shared_ptr<JobNode>> pendingMain;
	{
		std::lock_guard<std::mutex> lock(gState->mainQueueMutex);
		pendingMain.swap(gState->mainThreadQueue);
	}

	for (const std::shared_ptr<JobNode>& node : pendingMain)
	{
		gState->pendingMainThreadJobs.fetch_sub(1, std::memory_order_relaxed);
		node->finish();
	}
}

void JobManager::destroy()
{
	if (!gState) return;

	if (!gState->shuttingDown.load(std::memory_order_acquire) && gState->runtime.currentWorkerSlot() < 0)
	{
		shutdown();
	}

	delete gState;
	gState = nullptr;
}

bool JobManager::isInitialized() noexcept
{
	return gState != nullptr;
}

bool JobManager::isShuttingDown() noexcept
{
	return !gState || gState->shuttingDown.load(std::memory_order_acquire);
}

JobHandle JobManager::submit(std::function<void()> work, JobLane lane, const char* name)
{
	JobManagerState& state = requireState();

	if (!work)
	{
		std::cerr << "JobManager: cannot submit empty task" << std::endl;
		std::abort();
	}

	auto node = std::make_shared<JobNode>();
	node->lane = lane;
	node->name = name;

	if (state.shuttingDown.load(std::memory_order_acquire))
	{
		node->finish();
		return JobHandle(std::move(node));
	}

	node->work = std::move(work);
	std::atomic<std::size_t>& counter = pendingCounterForLane(state, lane);
	counter.fetch_add(1, std::memory_order_relaxed);

	if (lane == JobLane::MainThread)
	{
		std::lock_guard<std::mutex> lock(state.mainQueueMutex);
		if (state.shuttingDown.load(std::memory_order_acquire))
		{
			counter.fetch_sub(1, std::memory_order_relaxed);
			node->finish();
		}
		else
		{
			state.mainThreadQueue.push_back(node);
		}
		return JobHandle(std::move(node));
	}

	tf::Executor& targetExecutor =
	    (lane == JobLane::Background) ? state.runtime.backgroundExecutor() : state.runtime.executor();

	targetExecutor.silent_async([&state, node]() { runNode(state, *node); });
	return JobHandle(std::move(node));
}

void JobManager::wait(const JobHandle& handle)
{
	JobManagerState& state = requireState();

	if (!handle._node || handle._node->done.load(std::memory_order_acquire)) return;

	if (isMainThread() && handle._node->lane == JobLane::MainThread)
	{
		std::cerr << "JobManager: cannot block main thread waiting on a MainThread job" << std::endl;
		std::abort();
	}

	tf::Executor& workerExecutor = state.runtime.executor();
	if (workerExecutor.this_worker_id() >= 0)
	{
		workerExecutor.corun_until([&handle]() { return handle._node->done.load(std::memory_order_acquire); });
		return;
	}

	tf::Executor& bgExecutor = state.runtime.backgroundExecutor();
	if (bgExecutor.this_worker_id() >= 0)
	{
		bgExecutor.corun_until([&handle]() { return handle._node->done.load(std::memory_order_acquire); });
		return;
	}

	while (!handle._node->done.load(std::memory_order_acquire))
	{
		handle._node->done.wait(false, std::memory_order_acquire);
	}
}

void JobManager::waitAll(std::span<const JobHandle> handles)
{
	for (const JobHandle& handle : handles)
	{
		wait(handle);
	}
}

std::size_t JobManager::pumpMainThread(std::chrono::microseconds budget)
{
	JobManagerState& state = requireState();

	if (!isMainThread())
	{
		std::cerr << "JobManager: pumpMainThread must be called on the main thread" << std::endl;
		std::abort();
	}

#ifdef TRACY_ENABLE
	ZoneScopedN("JobManager::pumpMainThread");
#endif

	const auto startTime = std::chrono::steady_clock::now();
	std::size_t executedCount = 0;

	for (;;)
	{
		if (executedCount > 0 && budget != std::chrono::microseconds::max())
		{
			const auto elapsed =
			    std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - startTime);
			if (elapsed >= budget) break;
		}

		std::shared_ptr<JobNode> node;
		{
			std::lock_guard<std::mutex> lock(state.mainQueueMutex);
			if (state.mainThreadQueue.empty()) break;
			node = std::move(state.mainThreadQueue.front());
			state.mainThreadQueue.pop_front();
		}

		runNode(state, *node);
		++executedCount;
	}

	return executedCount;
}

void JobManager::parallelForRange(std::size_t count, std::size_t grainSize,
                                  const std::function<void(std::size_t begin, std::size_t end)>& body, const char* name)
{
	if (count == 0) return;

	JobManagerState& state = requireState();
	const std::size_t workers = state.runtime.workerCount();
	const std::size_t grain =
	    grainSize > 0 ? grainSize : std::max<std::size_t>(1, (count + workers * 4 - 1) / (workers * 4));

	if (count <= grain || workers <= 1 || state.shuttingDown.load(std::memory_order_acquire))
	{
#ifdef TRACY_ENABLE
		ZoneTransientN(zone, name ? name : "JobManager::parallelFor", true);
#else
		(void)name;
#endif
		body(0, count);
		return;
	}

	const std::size_t chunkCount = (count + grain - 1) / grain;
	tf::Taskflow taskflow;
	taskflow.for_each_index(std::size_t{0}, chunkCount, std::size_t{1},
	                        [count, grain, &body, name](std::size_t chunkIndex)
	                        {
#ifdef TRACY_ENABLE
		                        ZoneTransientN(zone, name ? name : "JobManager::parallelFor", true);
#else
		                        (void)name;
#endif
		                        const std::size_t begin = chunkIndex * grain;
		                        const std::size_t end = begin + std::min(grain, count - begin);
		                        body(begin, end);
	                        });

	tf::Executor& executor = state.runtime.executor();
	if (executor.this_worker_id() >= 0)
	{
		executor.corun(taskflow);
	}
	else
	{
		executor.run(taskflow).get();
	}
}

std::size_t JobManager::workerCount() noexcept
{
	return requireState().runtime.workerCount();
}

std::size_t JobManager::backgroundWorkerCount() noexcept
{
	return requireState().runtime.backgroundWorkerCount();
}

std::size_t JobManager::totalWorkerCount() noexcept
{
	return requireState().runtime.totalWorkerCount();
}

int JobManager::currentWorkerIndex() noexcept
{
	return requireState().runtime.currentWorkerIndex();
}

int JobManager::currentBackgroundWorkerIndex() noexcept
{
	return requireState().runtime.currentBackgroundWorkerIndex();
}

int JobManager::currentWorkerSlot() noexcept
{
	return requireState().runtime.currentWorkerSlot();
}

bool JobManager::isMainThread() noexcept
{
	return std::this_thread::get_id() == requireState().mainThreadId;
}

bool JobManager::isWorkerThread() noexcept
{
	return requireState().runtime.currentWorkerSlot() >= 0;
}

JobStats JobManager::stats() noexcept
{
	if (!gState) return {};

	JobStats result;
	result.workerThreads = gState->runtime.workerCount();
	result.backgroundThreads = gState->runtime.backgroundWorkerCount();
	result.pendingWorkerJobs = gState->pendingWorkerJobs.load(std::memory_order_relaxed);
	result.pendingBackgroundJobs = gState->pendingBackgroundJobs.load(std::memory_order_relaxed);
	result.pendingMainThreadJobs = gState->pendingMainThreadJobs.load(std::memory_order_relaxed);
	return result;
}
