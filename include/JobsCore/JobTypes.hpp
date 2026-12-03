#pragma once

#include <cstdint>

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
