#pragma once

#include <cstddef>
#include <cstdint>

#include "HalcyonExport.hpp"

enum class JobLane : uint8_t
{
	Worker = 0,
	Background = 1,
	MainThread = 2
};

enum class JobStatus : uint8_t
{
	Pending = 0,
	Running = 1,
	Completed = 2,
	Cancelled = 3
};

struct HALCYON_API JobStats
{
	std::size_t workerThreads = 0;
	std::size_t backgroundThreads = 0;
	std::size_t pendingWorkerJobs = 0;
	std::size_t pendingBackgroundJobs = 0;
	std::size_t pendingMainThreadJobs = 0;
};
