#pragma once

#include "../cler_scheduler_config.hpp"
#include "../../cler_platform.hpp"
#include "../../task_policies/cler_task_policy_base.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace cler {
    namespace sched {
    namespace detail {

        static constexpr size_t kNoSlot = (std::numeric_limits<size_t>::max)();
        static constexpr size_t kParkAfterZeroPasses = 4;
        // First park of a thread that nobody in the graph can wake (see IdleWaiter).
        static constexpr size_t kParkPollTimeoutUs = 64;
        static constexpr size_t kParkMaxTimeoutUs = 1000;

        // One slot per thread that runs blocks.
        template<typename TaskPolicy, size_t Slots>
        class ParkGroup {
        public:
            struct alignas(platform::cache_line_size) WorkerParkState {
                std::atomic<uint32_t> sleep_epoch{0};
                std::atomic<bool> parked{false};
                std::atomic<uint64_t> park_events{0};
            };

            WorkerParkState& operator[](size_t slot) { return _states[slot]; }
            const WorkerParkState& operator[](size_t slot) const { return _states[slot]; }

            void reset() {
                for (auto& state : _states) {
                    state.sleep_epoch.store(0, std::memory_order_relaxed);
                    state.parked.store(false, std::memory_order_relaxed);
                    state.park_events.store(0, std::memory_order_relaxed);
                }
            }

            // Orders the caller's channel commits before its reads of parked. Without
            // it both sides can miss each other and the sleeper waits out its timeout.
            static void prepare_wake() { std::atomic_thread_fence(std::memory_order_seq_cst); }

            void wake(size_t slot) {
                WorkerParkState& state = _states[slot];
                if (!state.parked.load(std::memory_order_relaxed)) return;
                if (!state.parked.exchange(false, std::memory_order_acq_rel)) return;
                state.sleep_epoch.fetch_add(1, std::memory_order_release);
                TaskPolicy::unpark(state.sleep_epoch);
            }

            void wake_range(size_t first, size_t count, size_t self_slot) {
                prepare_wake();
                for (size_t slot = first; slot < first + count; ++slot) {
                    if (slot != self_slot) wake(slot);
                }
            }

            void wake_all() {
                for (auto& state : _states) {
                    state.parked.store(false, std::memory_order_relaxed);
                    state.sleep_epoch.fetch_add(1, std::memory_order_release);
                    TaskPolicy::unpark(state.sleep_epoch);
                }
            }

            uint64_t total_park_events() const {
                uint64_t total = 0;
                for (const auto& state : _states) {
                    total += state.park_events.load(std::memory_order_relaxed);
                }
                return total;
            }

        private:
            std::array<WorkerParkState, Slots> _states;
        };

        // Idle side of one thread: spin a few passes, then arm, then park. The pass
        // that runs between arming and parking is the re-check that closes the race
        // with a waker, so callers must run every block between two on_idle() calls.
        // Time and hardware can make a block ready without any wake, so parking is
        // always bounded. Threads that depend on such blocks start from a short bound.
        template<typename TaskPolicy, typename ParkState>
        class IdleWaiter {
        public:
            IdleWaiter(ParkState& state, size_t spin_passes, size_t first_timeout_us = kParkMaxTimeoutUs)
                : _state(state), _spin_passes(spin_passes),
                  _first_timeout_us(first_timeout_us), _timeout_us(first_timeout_us) {}

            void on_progress() {
                _passes = 0;
                _timeout_us = _first_timeout_us;
                TaskPolicy::backoff_reset(_backoff);
                if (_armed) disarm();
            }

            // Returns true if it parked.
            bool on_idle() {
                if (_passes < _spin_passes) {
                    ++_passes;
                    TaskPolicy::backoff(_backoff);
                    return false;
                }
                if (!_armed) {
                    _observed_epoch = _state.sleep_epoch.load(std::memory_order_acquire);
                    _state.parked.store(true, std::memory_order_relaxed);
                    std::atomic_thread_fence(std::memory_order_seq_cst); // pairs with prepare_wake()
                    _armed = true;
                    return false;
                }
                _state.park_events.fetch_add(1, std::memory_order_relaxed);
                TaskPolicy::park(_state.sleep_epoch, _observed_epoch, _timeout_us);
                _timeout_us = (std::min)(_timeout_us * 2, kParkMaxTimeoutUs);
                if (_state.sleep_epoch.load(std::memory_order_acquire) != _observed_epoch) disarm();
                return true;
            }

            void disarm() {
                _armed = false;
                _state.parked.store(false, std::memory_order_relaxed);
            }

        private:
            ParkState& _state;
            size_t _spin_passes;
            size_t _first_timeout_us;
            size_t _timeout_us;
            size_t _passes = 0;
            uint32_t _observed_epoch = 0;
            bool _armed = false;
            BackoffState _backoff{};
        };

    }
    }
}
