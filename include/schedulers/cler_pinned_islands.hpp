#pragma once

#include "cler_scheduler_config.hpp"
#include "detail/cler_partition.hpp"
#include "detail/cler_park.hpp"
#include "detail/cler_barrier.hpp"
#include "../task_policies/cler_task_policy_base.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>

namespace cler {
    namespace sched {

        template<typename Host>
        struct PinnedIslandsScheduler {
            using TaskPolicy = typename Host::TaskPolicyType;
            using Partition = typename Host::PartitionType;
            using RepartitionBarrier = sched::detail::RepartitionBarrier<TaskPolicy>;

            static constexpr size_t CALIBRATION_DEADLINE_CHECK_PASSES = 256;
            static constexpr size_t kLeaderWorker = 0;

            struct State {
                detail::WorkerQueueScheduler<Host::block_count, DEFAULT_MAX_WORKERS> queues;
                Partition partition;
                RepartitionBarrier barrier;
                std::chrono::steady_clock::time_point calibration_deadline;
                std::chrono::steady_clock::time_point next_repartition_check;
                size_t pinned_worker_count = 0;

                void reset() {
                    partition = Partition{};
                    barrier.reset();
                    pinned_worker_count = 0;
                }
            };

            static void start(Host host, State& state, const FlowGraphConfig& config) {
                host.reset_stop_flag();
                host.prepare_run();

                if (config.collect_detailed_stats) {
                    host.mark_block_start_times();
                }

                host.warn_unresolved_edges();

                std::array<uint8_t, Host::block_count> regular_ids{};
                const size_t regular_count = host.collect_regular_blocks(regular_ids);

                state.calibration_deadline = std::chrono::steady_clock::now() +
                                             std::chrono::milliseconds(config.pinned_islands.calibration_ms);
                state.next_repartition_check = state.calibration_deadline;

                const size_t max_worker_count = (std::min)(DEFAULT_MAX_WORKERS, regular_count);
                const size_t requested_workers = config.pinned_islands.island_count != 0
                    ? config.pinned_islands.island_count
                    : config.num_workers;
                state.pinned_worker_count = regular_count == 0
                    ? 0
                    : (std::max)(size_t{1}, (std::min)(requested_workers, max_worker_count));

                host.launch_may_block_tasks_sampled(config);

                if (regular_count == 0) return;

                host.mark_item_counters();
                host.rebuild_partition(state.pinned_worker_count, false, state.partition);
                state.queues.initialize_islands(state.partition.block_ids.data(),
                                                state.partition.island_begin.data(),
                                                state.partition.island_count);
                host.assign_blocks_to_workers(state.queues, state.pinned_worker_count);

                State* state_ptr = &state;
                for (size_t worker_id = 0; worker_id < state.pinned_worker_count; ++worker_id) {
                    host.add_task([host, state_ptr, worker_id, config]() {
                        worker_loop(host, *state_ptr, worker_id, config);
                    });
                }
            }

            static void notify_stop(Host, State& state) {
                state.barrier.bump_epoch_and_unpark();
            }

        private:
            static void worker_loop(Host host, State& state, size_t worker_id, const FlowGraphConfig& config) {
                TaskPolicy::configure_thread_for_low_latency_sleep();
                if (!TaskPolicy::pin_to_core(config.pinned_islands.cpu_id_offset + worker_id)) {
                    host.note_affinity_failure();
                }

                auto waiter = host.idle_waiter(worker_id, config.pinned_islands.park_after_zero_passes);
                size_t passes_since_deadline_check = 0;
                bool pass_follows_park = false;

                while (!host.stop_requested()) {
                    state.queues.reset_pass(worker_id);
                    bool did_work_in_pass = false;
                    size_t block_idx;

                    while (state.queues.get_next_block(worker_id, block_idx)) {
                        if (host.stop_requested()) break;

                        auto t_before = config.collect_detailed_stats
                            ? std::chrono::high_resolution_clock::now()
                            : std::chrono::high_resolution_clock::time_point{};

                        bool block_did_work = host.execute_block_sampled(block_idx, config);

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

                    const bool deadline_check_due =
                        ++passes_since_deadline_check >= CALIBRATION_DEADLINE_CHECK_PASSES || pass_follows_park;
                    pass_follows_park = false;

                    if (worker_id == kLeaderWorker && deadline_check_due && !state.barrier.has_request()) {
                        passes_since_deadline_check = 0;
                        if (leader_should_repartition(host, state, config)) {
                            state.barrier.request_current_epoch();
                            host.wake_workers(worker_id, state.pinned_worker_count);
                        }
                    }

                    const uint32_t requested_generation = state.barrier.requested_generation();
                    if (requested_generation != RepartitionBarrier::kNoRequest) {
                        waiter.on_progress();
                        repartition_barrier(host, state, worker_id, requested_generation, config);
                        continue;
                    }

                    if (did_work_in_pass) {
                        waiter.on_progress();
                    } else {
                        pass_follows_park = waiter.on_idle();
                    }
                }

                waiter.disarm();

                host.note_worker_exit();
            }

            static bool leader_should_repartition(Host host, State& state, const FlowGraphConfig& config) {
                if (config.pinned_islands.island_count != 0) return false;

                const bool calibrated = state.barrier.count() != 0;
                if (calibrated && config.pinned_islands.repartition_check_ms == 0) return false;

                const auto now = std::chrono::steady_clock::now();
                if (!calibrated) return now >= state.calibration_deadline;
                if (now < state.next_repartition_check) return false;
                state.next_repartition_check = now + std::chrono::milliseconds(config.pinned_islands.repartition_check_ms);

                std::array<double, Host::block_count> weights{};
                host.collect_block_weights(state.partition, weights);

                Partition candidate;
                host.rebuild_partition(state.pinned_worker_count, true, candidate);

                return sched::detail::max_island_weight(candidate, weights) <
                       sched::detail::REPARTITION_IMPROVEMENT_RATIO * sched::detail::max_island_weight(state.partition, weights);
            }

            static void repartition_barrier(Host host, State& state, size_t worker_id, uint32_t generation,
                                            const FlowGraphConfig& config) {
                state.barrier.arrive(
                    worker_id == kLeaderWorker, generation, state.pinned_worker_count,
                    [host]() { return host.stop_requested(); },
                    [host, &state, worker_id]() mutable { host.wake_workers(worker_id, state.pinned_worker_count); },
                    [host, &state, &config]() mutable {
                        host.rebuild_partition(state.pinned_worker_count, true, state.partition);
                        host.mark_item_counters();
                        state.queues.initialize_islands(state.partition.block_ids.data(),
                                                state.partition.island_begin.data(),
                                                state.partition.island_count);
                        host.assign_blocks_to_workers(state.queues, state.pinned_worker_count);
                        state.next_repartition_check = std::chrono::steady_clock::now() +
                                                       std::chrono::milliseconds(config.pinned_islands.repartition_check_ms);
                    });
            }
        };

    }
}
