#include <e33/core/task_queue.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <thread>
#include <vector>

using e33::core::TaskQueue;

namespace
{

void run_all(TaskQueue& queue)
{
	queue.drain(
		[](TaskQueue::Task& task)
		{
			task();
		});
}

} // namespace

TEST_CASE("Tasks run in the order they were posted", "[core][task_queue]")
{
	TaskQueue queue;
	std::vector<int> order;
	for (int i = 0; i < 5; ++i)
	{
		queue.post(
			[&order, i]
			{
				order.push_back(i);
			});
	}
	CHECK_FALSE(queue.empty());
	run_all(queue);
	CHECK(order == std::vector<int>{ 0, 1, 2, 3, 4 });
	CHECK(queue.empty());
}

TEST_CASE("drain runs only what was posted before it", "[core][task_queue]")
{
	TaskQueue queue;
	int ran = 0;
	queue.post(
		[&]
		{
			++ran;
			queue.post(
				[&]
				{
					++ran;
				}); // posted during the drain: runs on the next drain
		});

	CHECK(queue.drain(
			  [](TaskQueue::Task& task)
			  {
				  task();
			  })
		  == 1);
	CHECK(ran == 1);
	CHECK(queue.drain(
			  [](TaskQueue::Task& task)
			  {
				  task();
			  })
		  == 1);
	CHECK(ran == 2);
}

TEST_CASE("An exception in one task does not stop the rest", "[core][task_queue]")
{
	TaskQueue queue;
	int ran = 0;
	queue.post(
		[&]
		{
			++ran;
		});
	queue.post(
		[]
		{
			throw std::runtime_error("boom");
		});
	queue.post(
		[&]
		{
			++ran;
		});

	const std::size_t count = queue.drain(
		[](TaskQueue::Task& task)
		{
			try
			{
				task();
			}
			catch (...)
			{}
		});
	CHECK(count == 3);
	CHECK(ran == 2);
}

TEST_CASE("Many producers all get their tasks through", "[core][task_queue]")
{
	TaskQueue queue;
	constexpr int producers = 8;
	constexpr int per_producer = 1000;

	std::vector<std::thread> threads;
	for (int t = 0; t < producers; ++t)
	{
		threads.emplace_back(
			[&queue]
			{
				for (int i = 0; i < per_producer; ++i)
				{
					queue.post([] {});
				}
			});
	}
	for (auto& thread : threads)
	{
		thread.join();
	}

	std::atomic<int> count = 0;
	queue.drain(
		[&count](TaskQueue::Task& task)
		{
			task();
			++count;
		});
	CHECK(count == producers * per_producer);
}
