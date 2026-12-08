#pragma once

#include <Orhescyon/Jobs/IJobSystem.hpp>

#include "HalcyonExport.hpp"

class HALCYON_API OrhescyonTaskflowAdapter final : public Orhescyon::IJobSystem
{
public:
	OrhescyonTaskflowAdapter() = default;

	void parallelFor(std::size_t count, const std::function<void(std::size_t)>& body) override;
};
