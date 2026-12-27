// Core runtime benchmark: synthetic shapes x schedulers x {paced, flat out}.
// Each configuration prints one CSV row. The payload is a running counter, so a
// lost, repeated or reordered sample is reported and fails the run.
//
//   perf_core_matrix [--seconds S] [--filter substring] [--msps R]
//
// Compare CPU only between rows that both report rate_ok=1, and alternate the
// binaries being compared: run-to-run spread is the smallest detectable effect.
#include "cler.hpp"
#include "cler_utils.hpp"
#include "task_policies/cler_desktop_tpolicy.hpp"
#include <sys/resource.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

using Sample = uint32_t;
using Clock = std::chrono::steady_clock;
constexpr size_t RING = 16384;
constexpr size_t BURST = 4096;
constexpr size_t STAMPS = 1 << 16;

int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}

struct Stamps {
    std::vector<std::atomic<int64_t>> commit_ns = std::vector<std::atomic<int64_t>>(STAMPS);
};

// msps == 0 runs flat out. Paced, it sleeps like a driver refill, then hands over one burst.
struct Source : public cler::BlockBase {
    static constexpr bool may_block = true;

    Source(double msps, Stamps& stamps) : BlockBase("source"), _stamps(stamps),
        _period(std::chrono::nanoseconds(msps > 0 ? static_cast<int64_t>(BURST * 1e3 / msps) : 0)) {}

    cler::Result<cler::Empty, cler::Error> procedure(cler::ChannelBase<Sample>* out) {
        if (_left == 0) {
            if (_period.count() > 0) {
                if (_next == Clock::time_point{}) _next = Clock::now();
                _next += _period;
                std::this_thread::sleep_until(_next);
            }
            _left = BURST;
        }
        auto [ptr, space] = out->write_dbf();
        const size_t n = std::min(space, _left);
        if (n == 0) return cler::Error::NotEnoughSpace;
        for (size_t i = 0; i < n; ++i) ptr[i] = _value + static_cast<Sample>(i);
        _value += static_cast<Sample>(n);
        _left -= n;
        if (_left == 0) {
            _stamps.commit_ns[(_burst++) % STAMPS].store(now_ns(), std::memory_order_relaxed);
        }
        out->commit_write(n);
        return cler::Empty{};
    }

    uint64_t bursts() const { return _burst; }

private:
    Stamps& _stamps;
    std::chrono::nanoseconds _period;
    Clock::time_point _next{};
    size_t _left = 0;
    uint64_t _burst = 0;
    Sample _value = 0;
};

template <size_t Outputs>
struct Stage : public cler::BlockBase {
    cler::Channel<Sample> in;

    Stage(const char* name, size_t work) : BlockBase(name), in(RING), _work(work) {}

    template <typename... Outs>
    cler::Result<cler::Empty, cler::Error> procedure(Outs*... outs) {
        static_assert(sizeof...(Outs) == Outputs);
        auto [rptr, avail] = in.read_dbf();
        size_t n = avail;
        std::array<Sample*, Outputs> dst{};
        size_t k = 0;
        ([&] { auto [w, s] = outs->write_dbf(); dst[k++] = w; n = std::min(n, s); }(), ...);
        if (n == 0) return cler::Error::NotEnoughSpaceOrSamples;
        for (size_t w = 0; w < _work; ++w) {
            float acc = _acc;
            for (size_t i = 0; i < n; ++i) acc = acc * 0.999f + static_cast<float>(rptr[i] & 0xff);
            _acc = acc;
        }
        for (Sample* d : dst) std::memcpy(d, rptr, n * sizeof(Sample));
        in.commit_read(n);
        (outs->commit_write(n), ...);
        return cler::Empty{};
    }

    volatile float _acc = 0.0f;

private:
    size_t _work;
};

struct Sink : public cler::BlockBase {
    cler::Channel<Sample> in;

    Sink(const char* name, Stamps& stamps) : BlockBase(name), in(RING), _stamps(stamps) {
        _latency_us.reserve(1 << 20);
    }

    cler::Result<cler::Empty, cler::Error> procedure() {
        auto [ptr, n] = in.read_dbf();
        if (n == 0) return cler::Error::NotEnoughSamples;
        Sample bad = 0;
        for (size_t i = 0; i < n; ++i) bad |= ptr[i] ^ (_expected + static_cast<Sample>(i));
        if (bad != 0) _errors++;
        _expected += static_cast<Sample>(n);
        _received += n;
        in.commit_read(n);
        const uint64_t bursts = _received / BURST;
        if (bursts != _bursts) {
            const int64_t now = now_ns();
            for (; _bursts < bursts; ++_bursts) {
                if (_latency_us.size() < _latency_us.capacity()) {
                    _latency_us.push_back(
                        (now - _stamps.commit_ns[_bursts % STAMPS].load(std::memory_order_relaxed)) * 1e-3f);
                }
            }
        }
        return cler::Empty{};
    }

    uint64_t received() const { return _received; }
    uint64_t errors() const { return _errors; }
    std::vector<float>& latency_us() { return _latency_us; }

private:
    Stamps& _stamps;
    Sample _expected = 0;
    uint64_t _received = 0;
    uint64_t _bursts = 0;
    uint64_t _errors = 0;
    std::vector<float> _latency_us;
};

struct Options {
    double seconds = 2.0;
    double msps = 4.0;
    std::string filter;
};

struct Usage {
    double cpu_s;
    long nvcsw;
    long nivcsw;
};

Usage usage() {
    rusage r{};
    getrusage(RUSAGE_SELF, &r);
    return {r.ru_utime.tv_sec + r.ru_stime.tv_sec + (r.ru_utime.tv_usec + r.ru_stime.tv_usec) * 1e-6,
            r.ru_nvcsw, r.ru_nivcsw};
}

template <typename Graph>
bool measure(const char* shape, const char* sched, bool paced, const Options& opt, Graph& fg,
             const cler::FlowGraphConfig& config, Source& source, std::vector<Sink*> sinks) {
    const Usage before = usage();
    const auto t0 = Clock::now();
    fg.run(config);
    std::this_thread::sleep_for(std::chrono::duration<double>(opt.seconds));
    fg.stop();
    const double wall = std::chrono::duration<double>(Clock::now() - t0).count();
    const Usage after = usage();

    uint64_t received = 0, errors = 0;
    std::vector<float> latency;
    for (Sink* s : sinks) {
        received += s->received();
        errors += s->errors();
        latency.insert(latency.end(), s->latency_us().begin(), s->latency_us().end());
    }
    std::sort(latency.begin(), latency.end());
    auto pct = [&](double p) { return latency.empty() ? 0.0f : latency[size_t(p * (latency.size() - 1))]; };
    const double per_sink = double(received) / sinks.size();
    const double msps = per_sink / wall * 1e-6;
    const double cpu = after.cpu_s - before.cpu_s;
    const bool rate_ok = !paced || msps > 0.97 * opt.msps;
    std::printf("%s,%s,%s,%.3f,%.4f,%.3f,%.1f,%.1f,%.0f,%.0f,%d,%llu\n", shape, sched, paced ? "paced" : "flat",
                msps, cpu / wall, cpu / per_sink * 1e9, pct(0.5), pct(0.99), (after.nvcsw - before.nvcsw) / wall,
                (after.nivcsw - before.nivcsw) / wall, rate_ok, static_cast<unsigned long long>(errors));
    std::fflush(stdout);
    return errors == 0;
}

bool chain(const char* sched, bool paced, const Options& opt, const cler::FlowGraphConfig& config) {
    auto stamps = std::make_unique<Stamps>();
    Source source(paced ? opt.msps : 0, *stamps);
    Stage<1> a("a", 1), b("b", 1), c("c", 1), d("d", 1), e("e", 1), f("f", 1);
    Sink sink("sink", *stamps);
    auto fg = cler::make_desktop_flowgraph(
        cler::BlockRunner(&source, &a.in), cler::BlockRunner(&a, &b.in), cler::BlockRunner(&b, &c.in),
        cler::BlockRunner(&c, &d.in), cler::BlockRunner(&d, &e.in), cler::BlockRunner(&e, &f.in),
        cler::BlockRunner(&f, &sink.in), cler::BlockRunner(&sink));
    return measure("chain", sched, paced, opt, fg, config, source, {&sink});
}

bool fanout(const char* sched, bool paced, const Options& opt, const cler::FlowGraphConfig& config) {
    auto stamps = std::make_unique<Stamps>();
    Source source(paced ? opt.msps : 0, *stamps);
    Stage<4> split("split", 0);
    Stage<1> a("a", 1), b("b", 1), c("c", 1), heavy("heavy", 16);
    Sink sa("sa", *stamps), sb("sb", *stamps), sc("sc", *stamps), sh("sh", *stamps);
    auto fg = cler::make_desktop_flowgraph(
        cler::BlockRunner(&source, &split.in),
        cler::BlockRunner(&split, &a.in, &b.in, &c.in, &heavy.in),
        cler::BlockRunner(&a, &sa.in), cler::BlockRunner(&sa), cler::BlockRunner(&b, &sb.in), cler::BlockRunner(&sb),
        cler::BlockRunner(&c, &sc.in), cler::BlockRunner(&sc), cler::BlockRunner(&heavy, &sh.in),
        cler::BlockRunner(&sh));
    return measure("fanout", sched, paced, opt, fg, config, source, {&sa, &sb, &sc, &sh});
}

}

int main(int argc, char** argv) {
    Options opt;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--seconds")) opt.seconds = std::atof(argv[i + 1]);
        else if (!std::strcmp(argv[i], "--msps")) opt.msps = std::atof(argv[i + 1]);
        else if (!std::strcmp(argv[i], "--filter")) opt.filter = argv[i + 1];
    }

    cler::FlowGraphConfig tpb;
    cler::FlowGraphConfig pool;
    pool.scheduler = cler::SchedulerType::FixedThreadPool;
    pool.num_workers = 2;
    cler::FlowGraphConfig pinned = cler::flowgraph_config::pinned_islands(2);
    pinned.pinned_islands.calibration_ms = 100;

    const std::pair<const char*, cler::FlowGraphConfig> schedulers[] = {
        {"thread_per_block", tpb}, {"fixed_pool", pool}, {"pinned_islands", pinned}};

    std::printf("shape,scheduler,mode,msps,cores,cpu_s_per_gsample,p50_us,p99_us,vcsw_s,ivcsw_s,rate_ok,errors\n");
    bool ok = true;
    for (bool paced : {true, false}) {
        for (const auto& [name, config] : schedulers) {
            const std::string mode = std::string(name) + (paced ? ",paced" : ",flat");
            if (("chain," + mode).find(opt.filter) != std::string::npos) ok &= chain(name, paced, opt, config);
            if (("fanout," + mode).find(opt.filter) != std::string::npos) ok &= fanout(name, paced, opt, config);
        }
    }
    return ok ? 0 : 1;
}
