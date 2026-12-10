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
#include <vector>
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
	CancellationSource shutdownCancelSource;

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

[[nodiscard]] bool shouldCancelNode(const JobManagerState& state, const JobNode& node) noexcept
{
	return state.shuttingDown.load(std::memory_order_acquire) ||
	       node.hasCancelledDependency.load(std::memory_order_acquire) || node.cancelToken.isCancelled();
}

void completeNode(JobManagerState& state, const std::shared_ptr<JobNode>& node, JobStatus finalStatus);
void dispatchNode(JobManagerState& state, const std::shared_ptr<JobNode>& node);

void executeNode(JobManagerState& state, const std::shared_ptr<JobNode>& node)
{
	if (shouldCancelNode(state, *node))
	{
		completeNode(state, node, JobStatus::Cancelled);
		return;
	}

	node->status.store(JobStatus::Running, std::memory_order_relaxed);
	{
#ifdef TRACY_ENABLE
		ZoneTransientN(zone, node->name ? node->name : "JobManager::job", true);
#endif
		node->work();
	}
	completeNode(state, node, JobStatus::Completed);
}

void dispatchNode(JobManagerState& state, const std::shared_ptr<JobNode>& node)
{
	if (shouldCancelNode(state, *node))
	{
		completeNode(state, node, JobStatus::Cancelled);
		return;
	}

	if (node->lane == JobLane::MainThread)
	{
		{
			std::lock_guard<std::mutex> lock(state.mainQueueMutex);
			if (!state.shuttingDown.load(std::memory_order_acquire))
			{
				state.mainThreadQueue.push_back(node);
				return;
			}
		}
		completeNode(state, node, JobStatus::Cancelled);
		return;
	}

	tf::Executor& targetExecutor =
	    (node->lane == JobLane::Background) ? state.runtime.backgroundExecutor() : state.runtime.executor();

	targetExecutor.silent_async([&state, node]() { executeNode(state, node); });
}

void completeNode(JobManagerState& state, const std::shared_ptr<JobNode>& node, JobStatus finalStatus)
{
	node->work = nullptr;

	std::vector<std::shared_ptr<JobNode>> readyDependents;
	bool decrementStats = false;
	{
		std::lock_guard<std::mutex> lock(node->dependentsMutex);
		if (node->countedInStats)
		{
			node->countedInStats = false;
			decrementStats = true;
		}
		node->closedForDependents = true;
		node->status.store(finalStatus, std::memory_order_release);
		readyDependents = std::move(node->dependents);
	}

	if (decrementStats)
	{
		pendingCounterForLane(state, node->lane).fetch_sub(1, std::memory_order_relaxed);
	}

	node->status.notify_all();

	for (const std::shared_ptr<JobNode>& dependent : readyDependents)
	{
		if (finalStatus == JobStatus::Cancelled)
		{
			dependent->hasCancelledDependency.store(true, std::memory_order_relaxed);
		}

		if (dependent->remainingDeps.fetch_sub(1, std::memory_order_acq_rel) == 1)
		{
			dispatchNode(state, dependent);
		}
	}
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
	gState->shutdownCancelSource.cancel();

	gState->runtime.waitForAll();

	std::deque<std::shared_ptr<JobNode>> pendingMain;
	{
		std::lock_guard<std::mutex> lock(gState->mainQueueMutex);
		pendingMain.swap(gState->mainThreadQueue);
	}

	for (const std::shared_ptr<JobNode>& node : pendingMain)
	{
		completeNode(*gState, node, JobStatus::Cancelled);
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

CancellationToken JobManager::shutdownToken() noexcept
{
	return requireState().shutdownCancelSource.token();
}

JobHandle JobManager::submit(std::function<void()> work, const JobDesc& desc)
{
	JobManagerState& state = requireState();

	if (!work)
	{
		std::cerr << "JobManager: cannot submit empty task" << std::endl;
		std::abort();
	}

	auto node = std::make_shared<JobNode>();
	node->lane = desc.lane;
	node->name = desc.name;
	node->cancelToken = desc.cancelToken;
	node->work = std::move(work);
	node->countedInStats = true;
	pendingCounterForLane(state, node->lane).fetch_add(1, std::memory_order_relaxed);

	if (shouldCancelNode(state, *node))
	{
		completeNode(state, node, JobStatus::Cancelled);
		return JobHandle(std::move(node));
	}

	for (const JobHandle& dep : desc.dependencies)
	{
		if (!dep._node) continue;

		std::lock_guard<std::mutex> lock(dep._node->dependentsMutex);
		if (!dep._node->closedForDependents)
		{
			node->remainingDeps.fetch_add(1, std::memory_order_relaxed);
			dep._node->dependents.push_back(node);
		}
		else if (dep._node->status.load(std::memory_order_acquire) == JobStatus::Cancelled)
		{
			node->hasCancelledDependency.store(true, std::memory_order_relaxed);
		}
	}

	if (node->remainingDeps.fetch_sub(1, std::memory_order_acq_rel) == 1)
	{
		dispatchNode(state, node);
	}

	return JobHandle(std::move(node));
}

JobHandle JobManager::then(const JobHandle& dependency, std::function<void()> work, JobLane lane, const char* name)
{
	const JobHandle deps[] = {dependency};
	return submit(std::move(work), JobDesc{lane, name, deps});
}

void JobManager::wait(const JobHandle& handle)
{
	JobManagerState& state = requireState();

	if (!handle._node) return;
	if (JobNode::isTerminal(handle._node->status.load(std::memory_order_acquire))) return;

	if (isMainThread() && handle._node->lane == JobLane::MainThread)
	{
		std::cerr << "JobManager: cannot block main thread waiting on a MainThread job" << std::endl;
		std::abort();
	}

	tf::Executor& workerExecutor = state.runtime.executor();
	if (workerExecutor.this_worker_id() >= 0)
	{
		workerExecutor.corun_until([&handle]()
		                           { return JobNode::isTerminal(handle._node->status.load(std::memory_order_acquire)); });
		return;
	}

	tf::Executor& bgExecutor = state.runtime.backgroundExecutor();
	if (bgExecutor.this_worker_id() >= 0)
	{
		bgExecutor.corun_until([&handle]()
		                       { return JobNode::isTerminal(handle._node->status.load(std::memory_order_acquire)); });
		return;
	}

	for (JobStatus current = handle._node->status.load(std::memory_order_acquire); !JobNode::isTerminal(current);
	     current = handle._node->status.load(std::memory_order_acquire))
	{
		handle._node->status.wait(current, std::memory_order_acquire);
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

		executeNode(state, node);
		++executedCount;
	}

	return executedCount;
}

void JobManager::parallelForRange(std::size_t count, std::size_t grainSize,
                                  const std::function<void(std::size_t begin, std::size_t end)>& body, const char* name)
{
	if (count == 0) return;

	JobManagerState& state = requireState();
	const std::size_t maxParticipants = state.runtime.workerCount() + 1;
	const std::size_t targetChunks = maxParticipants * 4;
	const std::size_t grain =
	    grainSize > 0 ? grainSize : std::max<std::size_t>(1, (count + targetChunks - 1) / targetChunks);

	if (count <= grain || state.shuttingDown.load(std::memory_order_acquire))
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
	const std::size_t participantCount = std::min(chunkCount, maxParticipants);
	const std::size_t asyncTaskCount = participantCount - 1;

	std::atomic<std::size_t> nextChunk{0};
	// Heap-allocated because the last worker may still call notify_all() after the caller observes zero and returns.
	auto remainingTasks = std::make_shared<std::atomic<std::size_t>>(asyncTaskCount);

	auto runChunks = [count, grain, chunkCount, &nextChunk, &body, name]()
	{
#ifdef TRACY_ENABLE
		ZoneTransientN(zone, name ? name : "JobManager::parallelFor", true);
#else
		(void)name;
#endif
		for (;;)
		{
			const std::size_t chunkIndex = nextChunk.fetch_add(1, std::memory_order_relaxed);
			if (chunkIndex >= chunkCount) break;

			const std::size_t begin = chunkIndex * grain;
			const std::size_t end = begin + std::min(grain, count - begin);
			body(begin, end);
		}
	};

	tf::Executor& workerExecutor = state.runtime.executor();
	for (std::size_t taskIndex = 0; taskIndex < asyncTaskCount; ++taskIndex)
	{
		workerExecutor.silent_async(
		    [&runChunks, remainingTasks]()
		    {
			    runChunks();
			    if (remainingTasks->fetch_sub(1, std::memory_order_acq_rel) == 1)
			    {
				    remainingTasks->notify_all();
			    }
		    });
	}

	// Participate on the calling thread as well so small batches make immediate progress without wakeup stalls.
	runChunks();

	if (workerExecutor.this_worker_id() >= 0)
	{
		workerExecutor.corun_until([&remainingTasks]() { return remainingTasks->load(std::memory_order_acquire) == 0; });
	}
	else if (tf::Executor& bgExecutor = state.runtime.backgroundExecutor(); bgExecutor.this_worker_id() >= 0)
	{
		bgExecutor.corun_until([&remainingTasks]() { return remainingTasks->load(std::memory_order_acquire) == 0; });
	}
	else
	{
		for (std::size_t pending = remainingTasks->load(std::memory_order_acquire); pending != 0;
		     pending = remainingTasks->load(std::memory_order_acquire))
		{
			remainingTasks->wait(pending, std::memory_order_acquire);
		}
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
