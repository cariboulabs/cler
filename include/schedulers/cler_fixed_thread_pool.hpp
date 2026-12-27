#pragma once

#include "detail/cler_partition.hpp"
#include "detail/cler_park.hpp"
#include "../task_policies/cler_task_policy_base.hpp"
#include <algorithm>
#include <chrono>
#include "cler_scheduler_config.hpp"
#include <array>
#include <cstddef>
#include <cstdint>

namespace cler {
    namespace sched {

        template<typename Host>
        struct FixedThreadPoolScheduler {
            using TaskPolicy = typename Host::TaskPolicyType;

            struct State {
                detail::WorkerQueueScheduler<Host::block_count, DEFAULT_MAX_WORKERS> queues;
            };

            static void start(Host host, State& state, const FlowGraphConfig& config) {
                host.reset_stop_flag();
                host.prepare_run();

                if (config.collect_detailed_stats) {
                    host.mark_block_start_times();
                }

                std::array<uint8_t, Host::block_count> regular_ids{};
                const size_t regular_count = host.collect_regular_blocks(regular_ids);

                host.launch_may_block_tasks(config);

                if (regular_count == 0) return;

                const size_t max_worker_count = (std::min)(DEFAULT_MAX_WORKERS, regular_count);
                const size_t requested_workers = (std::max)(size_t{2}, config.num_workers);
                const size_t effective_worker_count = (std::max)(size_t{1}, (std::min)(requested_workers, max_worker_count));

                if (effective_worker_count >= regular_count) {
                    host.launch_task_per_regular_block(config);
                } else {
                    state.queues.initialize(regular_ids.data(), regular_count, effective_worker_count);
                    host.assign_blocks_to_workers(state.queues, effective_worker_count);

                    // The partition hands out contiguous chunks, so the tail workers can end
                    // up with nothing; spawning them would leave threads backing off forever.
                    size_t staffed = 0;
                    while (staffed < effective_worker_count && state.queues.worker_block_count(staffed) > 0) ++staffed;

                    for (size_t worker_id = 0; worker_id < staffed; ++worker_id) {
                        State* state_ptr = &state;
                        host.add_task([host, state_ptr, worker_id, config]() {
                            worker_loop(host, *state_ptr, worker_id, config);
                        });
                    }
                }
            }

            static void notify_stop(Host, State&) {}

        private:
            static void worker_loop(Host host, State& state, size_t worker_id, const FlowGraphConfig& config) {
                TaskPolicy::configure_thread_for_low_latency_sleep();
                if (config.fixed_thread_pool.pin_workers) {
                    TaskPolicy::pin_to_core(worker_id);
                }

                size_t first_timeout_us = detail::kParkMaxTimeoutUs;
                for (size_t i = 0; i < Host::block_count; ++i) {
                    if (state.queues.is_block_owner(worker_id, i)) {
                        first_timeout_us = (std::min)(first_timeout_us, host.first_park_timeout_us(i));
                    }
                }
                auto waiter = host.idle_waiter(worker_id, detail::kParkAfterZeroPasses, first_timeout_us);

                while (!host.stop_requested()) {
                    state.queues.reset_pass(worker_id);
                    bool did_work_in_pass = false;
                    size_t block_idx;

                    while (state.queues.get_next_block(worker_id, block_idx)) {
                        if (host.stop_requested()) break;

                        auto t_before = config.collect_detailed_stats
                            ? std::chrono::high_resolution_clock::now()
                            : std::chrono::high_resolution_clock::time_point{};

                        bool block_did_work = host.execute_block(block_idx, config);

                        if (!block_did_work && config.collect_detailed_stats) {
                            auto t_after = std::chrono::high_resolution_clock::now();
                            std::chrono::duration<double> dt = t_after - t_before;
                            host.add_block_dead_time(block_idx, dt.count());
                        }

                        if (block_did_work) {
                            did_work_in_pass = true;
                            host.wake_neighbors(block_idx, worker_id);
                        }
                    }

                    if (did_work_in_pass) {
                        waiter.on_progress();
                    } else {
                        waiter.on_idle();
                    }
                }

                host.note_worker_exit();
            }
        };

    }
}
