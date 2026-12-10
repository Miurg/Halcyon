#include "JobsCore/CancellationToken.hpp"

#include <utility>

CancellationToken::CancellationToken(std::shared_ptr<std::atomic<bool>> state) noexcept : _state(std::move(state)) {}

bool CancellationToken::canBeCancelled() const noexcept
{
	return static_cast<bool>(_state);
}

bool CancellationToken::isCancelled() const noexcept
{
	return _state && _state->load(std::memory_order_acquire);
}

CancellationSource::CancellationSource() : _state(std::make_shared<std::atomic<bool>>(false)) {}

void CancellationSource::cancel() noexcept
{
	if (_state)
	{
		_state->store(true, std::memory_order_release);
	}
}

bool CancellationSource::isCancelled() const noexcept
{
	return _state && _state->load(std::memory_order_acquire);
}

CancellationToken CancellationSource::token() const noexcept
{
	return CancellationToken(_state);
}
