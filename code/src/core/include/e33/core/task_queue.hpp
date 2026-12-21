#pragma once

#include <atomic>
#include <functional>
#include <utility>

namespace e33::core
{

// Multi-producer, single-consumer queue. post() may be called from any thread; drain() runs only on the thread
// that owns the consumer (the game thread). Tasks run in the order they were posted.
//
// Implemented as a lock-free intrusive stack: producers push with a CAS, the consumer takes the whole stack with
// one exchange and reverses it to restore FIFO order. Nodes are heap-allocated; the consumer frees them.
class TaskQueue
{
public:
	using Task = std::move_only_function<void()>;

	TaskQueue() = default;
	~TaskQueue()
	{
		Node* node = m_head.exchange(nullptr, std::memory_order_acquire);
		while (node != nullptr)
		{
			Node* next = node->next;
			delete node;
			node = next;
		}
	}

	TaskQueue(const TaskQueue&) = delete;
	TaskQueue& operator=(const TaskQueue&) = delete;

	void post(Task task)
	{
		Node* node = new Node{ nullptr, std::move(task) };
		node->next = m_head.load(std::memory_order_relaxed);
		while (!m_head.compare_exchange_weak(node->next, node, std::memory_order_release, std::memory_order_relaxed))
		{
		}
	}

	// Runs every task posted before this call. `run` is given each task and decides how to invoke it (for
	// example wrapping it so an exception does not stop the rest). Returns the number of tasks run.
	template<typename Run> std::size_t drain(Run&& run)
	{
		Node* node = m_head.exchange(nullptr, std::memory_order_acquire);

		Node* ordered = nullptr;
		while (node != nullptr)
		{
			Node* next = node->next;
			node->next = ordered;
			ordered = node;
			node = next;
		}

		std::size_t count = 0;
		while (ordered != nullptr)
		{
			Node* next = ordered->next;
			run(ordered->task);
			delete ordered;
			ordered = next;
			++count;
		}
		return count;
	}

	[[nodiscard]] bool empty() const noexcept
	{
		return m_head.load(std::memory_order_relaxed) == nullptr;
	}

private:
	struct Node
	{
		Node* next;
		Task task;
	};

	std::atomic<Node*> m_head = nullptr;
};

} // namespace e33::core
