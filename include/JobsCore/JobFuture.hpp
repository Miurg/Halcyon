#pragma once

#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

#include "JobsCore/JobHandle.hpp"
#include "JobsCore/JobTypes.hpp"

namespace detail
{
template <typename T>
struct JobFutureState
{
	std::optional<T> value;
};

template <>
struct JobFutureState<void>
{
};
} // namespace detail

template <typename T>
class JobFuture final
{
public:
	JobFuture() = default;

	[[nodiscard]] bool valid() const noexcept
	{
		return _handle.valid();
	}

	[[nodiscard]] bool isDone() const noexcept
	{
		return _handle.isDone();
	}

	[[nodiscard]] JobStatus status() const noexcept
	{
		return _handle.status();
	}

	[[nodiscard]] const JobHandle& handle() const noexcept
	{
		return _handle;
	}

	void wait() const;

	[[nodiscard]] bool hasValue() const noexcept
	{
		if constexpr (std::is_void_v<T>)
		{
			return _handle.valid() && _handle.status() == JobStatus::Completed;
		}
		else
		{
			return _state && _handle.status() == JobStatus::Completed && _state->value.has_value();
		}
	}

	T get()
	{
		if (!_handle.valid())
		{
			std::cerr << "JobFuture: get() on invalid future" << std::endl;
			std::abort();
		}

		wait();

		if (_handle.status() != JobStatus::Completed)
		{
			std::cerr << "JobFuture: get() on cancelled task" << std::endl;
			std::abort();
		}

		if constexpr (!std::is_void_v<T>)
		{
			if (!_state || !_state->value.has_value())
			{
				std::cerr << "JobFuture: result already consumed" << std::endl;
				std::abort();
			}
			T result = std::move(*_state->value);
			_state->value.reset();
			return result;
		}
	}

private:
	friend class JobManager;

	JobFuture(JobHandle handle, std::shared_ptr<detail::JobFutureState<T>> state) noexcept
	    : _handle(std::move(handle)), _state(std::move(state))
	{
	}

	JobHandle _handle;
	std::shared_ptr<detail::JobFutureState<T>> _state;
};
