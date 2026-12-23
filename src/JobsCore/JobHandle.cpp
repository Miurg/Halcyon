#include "JobsCore/JobHandle.hpp"

#include <utility>

#include "JobsCore/JobNode.hpp"

JobHandle::JobHandle(std::shared_ptr<JobNode> node) noexcept : _node(std::move(node)) {}

bool JobHandle::valid() const noexcept
{
	return static_cast<bool>(_node);
}

bool JobHandle::isDone() const noexcept
{
	return !_node || _node->done.load(std::memory_order_acquire);
}
