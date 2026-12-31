#include "pch.hpp"

#include <gtest/gtest.h>

#include "lib/logging/in_memory_logger.hpp"
#include "lib/thread/thread_pool.hpp"

TEST(LibTest, ThreadPoolShutdownRunsTheTasksSubmittedByATaskThatIsStillRunning) {
	InMemoryLogger logger {};
	ThreadPool threadPool { logger, 2 };
	std::atomic_bool executed = false;

	threadPool.detach_task([&threadPool, &executed] {
		while (!threadPool.isStopped()) {
			std::this_thread::yield();
		}

		// Give shutdown() time to start destroying the pool
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		threadPool.detach_task([&executed] { executed = true; });
	});
	threadPool.shutdown();

	EXPECT_TRUE(executed.load());
}
