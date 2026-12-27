#pragma once

#include "cler_task_policy_base.hpp"
#include <zephyr/kernel.h>
#include <zephyr/sys/sem.h>

namespace cler {

#ifndef CLER_ZEPHYR_STACK_SIZE
#define CLER_ZEPHYR_STACK_SIZE 4096
#endif

#ifndef CLER_ZEPHYR_PRIORITY
#define CLER_ZEPHYR_PRIORITY 5
#endif

struct ZephyrTaskPolicy : TaskPolicyBase<ZephyrTaskPolicy> {
    // Import default implementations from base
    using TaskPolicyBase<ZephyrTaskPolicy>::relax;
    using TaskPolicyBase<ZephyrTaskPolicy>::pin_to_core;
    
    struct TaskData {
        void* callable;
        void (*invoke)(void*);
        void (*destroy)(void*);
        // The kernel links this into its own lists, so it lives here on the heap:
        // the wrapper is assigned into the task array and moves.
        struct k_thread thread_data;
    };

    struct TaskWrapper {
        k_thread_stack_t* stack_mem = nullptr;
        TaskData* task_data = nullptr;
        bool task_completed = false;
    };

    using task_type = TaskWrapper;

    template<typename Func>
    struct TaskHelper {
        static void invoke(void* callable) {
            (*static_cast<Func*>(callable))();
        }

        static void destroy(void* callable) {
            delete static_cast<Func*>(callable);
        }
    };

    template<typename Func>
    static task_type create_task(Func&& f) {
        task_type wrapper;

        wrapper.stack_mem = new k_thread_stack_t[CLER_ZEPHYR_STACK_SIZE];
        if (!wrapper.stack_mem) return wrapper;

        using FuncType = typename std::decay<Func>::type;
        auto* task_data = new TaskData{
            new FuncType(std::forward<Func>(f)),
            &TaskHelper<FuncType>::invoke,
            &TaskHelper<FuncType>::destroy,
            {}
        };

        wrapper.task_data = task_data;

        k_thread_create(&task_data->thread_data,
                        wrapper.stack_mem,
                        CLER_ZEPHYR_STACK_SIZE,
                        thread_entry_point,
                        task_data, nullptr, nullptr,
                        CLER_ZEPHYR_PRIORITY,
                        0, K_NO_WAIT);

        return wrapper;
    }

    static void join_task(task_type& wrapper) {
        if (!wrapper.task_completed && wrapper.task_data) {
            k_thread_join(&wrapper.task_data->thread_data, K_FOREVER);

            wrapper.task_data->destroy(wrapper.task_data->callable);
            delete wrapper.task_data;
            delete[] wrapper.stack_mem;
            wrapper.task_completed = true;
        }
    }

    static void yield() {
        k_yield();
    }

    static void sleep_us(size_t us) {
        k_usleep(us);
    }

private:
    static void thread_entry_point(void* p1, void*, void*) {
        auto* data = static_cast<TaskData*>(p1);
        if (data && data->callable && data->invoke) {
            data->invoke(data->callable);
        }
    }
};

// Factory and alias for Zephyr

template<typename... Runners>
auto make_zephyr_flowgraph(Runners&&... runners) {
    return cler::FlowGraph<cler::ZephyrTaskPolicy, std::decay_t<Runners>...>(
        std::forward<Runners>(runners)...);
}

template<typename... BlockRunners>
using ZephyrFlowGraph = FlowGraph<ZephyrTaskPolicy, BlockRunners...>;

} // namespace cler