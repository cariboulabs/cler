// The kernel and the task keep the addresses create_task() handed them, so the
// wrapper must survive being assigned into the flowgraph's task array.
#include <gtest/gtest.h>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <thread>
#include "cler.hpp"
#include RTOS_POLICY_HEADER

TEST(RtosTaskPolicyTest, JoinReturnsAfterWrapperIsAssigned) {
    std::atomic<bool> joined{false};
    std::thread watchdog([&] {
        for (int i = 0; i < 200 && !joined.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (!joined.load()) {
            std::fprintf(stderr, "join_task() hung\n");
            std::_Exit(1);
        }
    });

    std::atomic<int> runs{0};
    RTOS_POLICY::task_type tasks[4]{};
    for (auto& task : tasks) task = RTOS_POLICY::create_task([&runs] { runs.fetch_add(1); });
    for (auto& task : tasks) RTOS_POLICY::join_task(task);

    joined.store(true);
    watchdog.join();
    EXPECT_EQ(runs.load(), 4);
}
