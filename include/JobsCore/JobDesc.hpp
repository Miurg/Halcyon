#pragma once

#include <span>

#include "HalcyonExport.hpp"
#include "JobsCore/CancellationToken.hpp"
#include "JobsCore/JobHandle.hpp"
#include "JobsCore/JobTypes.hpp"

struct HALCYON_API JobDesc
{
	JobLane lane = JobLane::Worker;
	const char* name = nullptr;
	std::span<const JobHandle> dependencies{};
	CancellationToken cancelToken{};
};
