// Parks normally time out within 1 ms, which hides a missing wake as mere
// slowness. Here a park lasts 2 s, so any wake that does not arrive is a stall.
#include <gtest/gtest.h>
#include "cler.hpp"
#include "cler_utils.hpp"
#include "task_policies/cler_desktop_tpolicy.hpp"
#include <atomic>
#include <chrono>
#include <thread>

namespace {

using Clock = std::chrono::steady_clock;
constexpr size_t kCapacity = 1024;
constexpr auto kStall = std::chrono::milliseconds(500);

struct LongParkPolicy : cler::DesktopTaskPolicy {
    static void park(const std::atomic<uint32_t>& epoch, uint32_t expected, size_t = 0) {
        cler::DesktopTaskPolicy::park(epoch, expected, 999999);
        if (epoch.load(std::memory_order_acquire) == expected)
            cler::DesktopTaskPolicy::park(epoch, expected, 999999);
    }
};

struct Source : public cler::BlockBase {
    static constexpr bool may_block = true;
    Source(size_t chunk, std::chrono::microseconds period) : BlockBase("source"), _chunk(chunk), _period(period) {}

    cler::Result<cler::Empty, cler::Error> procedure(cler::ChannelBase<uint32_t>* out) {
        if (_left == 0) {
            if (_period.count() > 0) std::this_thread::sleep_for(_period);
            _left = _chunk;
        }
        auto [ptr, space] = out->write_dbf();
        const size_t n = std::min(space, _left);
        if (n == 0) return cler::Error::NotEnoughSpace;
        for (size_t i = 0; i < n; ++i) ptr[i] = _value++;
        out->commit_write(n);
        _left -= n;
        return cler::Empty{};
    }

private:
    size_t _chunk;
    std::chrono::microseconds _period;
    size_t _left = 0;
    uint32_t _value = 0;
};

struct Pass : public cler::BlockBase {
    cler::Channel<uint32_t> in;
    explicit Pass(const char* name) : BlockBase(name), in(kCapacity) {}

    cler::Result<cler::Empty, cler::Error> procedure(cler::ChannelBase<uint32_t>* out) {
        auto [rptr, avail] = in.read_dbf();
        auto [wptr, space] = out->write_dbf();
        const size_t n = std::min(avail, space);
        if (n == 0) return cler::Error::NotEnoughSpaceOrSamples;
        std::copy_n(rptr, n, wptr);
        in.commit_read(n);
        out->commit_write(n);
        return cler::Empty{};
    }
};

struct Sink : public cler::BlockBase {
    static constexpr bool may_block = true;
    cler::Channel<uint32_t> in;
    explicit Sink(std::chrono::microseconds hold) : BlockBase("sink"), in(kCapacity), _hold(hold) {}

    cler::Result<cler::Empty, cler::Error> procedure() {
        auto [ptr, n] = in.read_dbf();
        if (n == 0) return cler::Error::NotEnoughSamples;
        for (size_t i = 0; i < n; ++i) ordered = ordered && ptr[i] == _expected++;
        const auto now = Clock::now();
        if (received > 0) worst_gap = std::max(worst_gap, now - _last);
        _last = now;
        if (_hold.count() > 0) std::this_thread::sleep_for(_hold);
        in.commit_read(n);
        received += n;
        return cler::Empty{};
    }

    // Written by the sink's thread, read after stop().
    size_t received = 0;
    bool ordered = true;
    Clock::duration worst_gap{};

private:
    std::chrono::microseconds _hold;
    uint32_t _expected = 0;
    Clock::time_point _last{};
};

void expect_no_stall(cler::SchedulerType scheduler, size_t chunk, std::chrono::microseconds period,
                     std::chrono::microseconds hold) {
    Source source(chunk, period);
    Pass a("a"), b("b"), c("c");
    Sink sink(hold);
    cler::FlowGraph<LongParkPolicy, decltype(cler::BlockRunner(&source, &a.in)), decltype(cler::BlockRunner(&a, &b.in)),
                    decltype(cler::BlockRunner(&b, &c.in)), decltype(cler::BlockRunner(&c, &sink.in)),
                    decltype(cler::BlockRunner(&sink))>
        fg(cler::BlockRunner(&source, &a.in), cler::BlockRunner(&a, &b.in), cler::BlockRunner(&b, &c.in),
           cler::BlockRunner(&c, &sink.in), cler::BlockRunner(&sink));

    cler::FlowGraphConfig config;
    config.scheduler = scheduler;
    config.num_workers = 2;
    config.pinned_islands.calibration_ms = 200;

    const auto started = Clock::now();
    fg.run(config);
    std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    const auto stopping = Clock::now();
    fg.stop();

    EXPECT_LT(Clock::now() - stopping, kStall) << "stop() waited for a parked thread";
    EXPECT_TRUE(sink.ordered);
    EXPECT_GT(sink.received, 100 * chunk) << "graph stalled";
    EXPECT_LT(sink.worst_gap, kStall);
}

struct WakeupTest : ::testing::TestWithParam<cler::SchedulerType> {};

TEST_P(WakeupTest, ConsumersParkedOnEmptyInputAreWoken) {
    expect_no_stall(GetParam(), 64, std::chrono::microseconds(3000), std::chrono::microseconds(0));
}

TEST_P(WakeupTest, ProducersParkedOnFullOutputAreWoken) {
    expect_no_stall(GetParam(), 256, std::chrono::microseconds(0), std::chrono::microseconds(3000));
}

INSTANTIATE_TEST_SUITE_P(Schedulers, WakeupTest,
                         ::testing::Values(cler::SchedulerType::ThreadPerBlock, cler::SchedulerType::FixedThreadPool,
                                           cler::SchedulerType::PinnedIslands));

}
