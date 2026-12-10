#pragma once

#include <atomic>
#include <memory>

#include "HalcyonExport.hpp"

class CancellationSource;

class HALCYON_API CancellationToken final
{
public:
	CancellationToken() = default;

	[[nodiscard]] bool canBeCancelled() const noexcept;
	[[nodiscard]] bool isCancelled() const noexcept;

private:
	friend class CancellationSource;

	explicit CancellationToken(std::shared_ptr<std::atomic<bool>> state) noexcept;

	std::shared_ptr<std::atomic<bool>> _state;
};

class HALCYON_API CancellationSource final
{
public:
	CancellationSource();

	void cancel() noexcept;
	[[nodiscard]] bool isCancelled() const noexcept;
	[[nodiscard]] CancellationToken token() const noexcept;

private:
	std::shared_ptr<std::atomic<bool>> _state;
};
