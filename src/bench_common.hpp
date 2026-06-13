// bench_common.hpp -- one synthetic-flow driver, two books.
//
// bench_book.cpp and bench_baseline.cpp run THIS EXACT driver over the
// array+bitmap engine and the std::map baseline respectively: same op mix,
// same seed, same price process, same measurement points. Any difference in
// the printed numbers is the data structure, not the harness.
//
// Methodology (also restated in the README):
//   * Single thread, pinned to one core, raised priority.
//   * Op inputs are generated OUTSIDE the timed region; the rdtsc pair wraps
//     only the engine call. Timestamp overhead (~the cost of two fenced TSC
//     reads) is included in every sample and is not subtracted.
//   * Default mix 50% passive add / 40% cancel / 10% aggressive cross, prices
//     a discretized normal around the prevailing mid (doubles live in the
//     GENERATOR only; the book never sees one).
//   * Warmup ops run before any sample is recorded (default 1M / measured 10M).
#pragma once

// cpu_set_t / CPU_SET / pthread_setaffinity_np are glibc extensions gated behind
// _GNU_SOURCE; it must be defined before any system header. This header is the
// first include in both bench tools, so defining it here is safe.
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif

// The optional CSV dump uses std::fopen; MSVC flags it under /W4. This is a
// benchmark tool writing a local file, not the engine, so opt out of the
// non-portable *_s replacement rather than fork the code per compiler.
#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#  define _CRT_SECURE_NO_WARNINGS 1
#endif

#include "lob/clock.hpp"
#include "lob/hist.hpp"
#include "lob/types.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <pthread.h>
#  include <sched.h>
#endif

#if defined(_M_X64) || defined(_M_IX86)
#  include <intrin.h>
#  define LOB_HAVE_CPUID 1
#elif defined(__x86_64__) || defined(__i386__)
#  include <cpuid.h>
#  define LOB_HAVE_CPUID 1
#else
#  define LOB_HAVE_CPUID 0
#endif

namespace lob::bench {

inline void pin_to_core(unsigned core) {
#if defined(_WIN32)
    SetThreadAffinityMask(GetCurrentThread(), DWORD_PTR{1} << core);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#else
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(core, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
#endif
}

inline std::string cpu_brand() {
#if LOB_HAVE_CPUID
    int regs[4] = {0, 0, 0, 0};
    char brand[49] = {};
    for (unsigned i = 0; i < 3; ++i) {
#  if defined(_MSC_VER)
        __cpuid(regs, static_cast<int>(0x80000002u + i));
#  else
        __get_cpuid(0x80000002u + i,
                    reinterpret_cast<unsigned*>(&regs[0]), reinterpret_cast<unsigned*>(&regs[1]),
                    reinterpret_cast<unsigned*>(&regs[2]), reinterpret_cast<unsigned*>(&regs[3]));
#  endif
        std::memcpy(brand + i * 16, regs, 16);
    }
    return brand;
#else
    return "unknown (non-x86)";
#endif
}

struct Args {
    std::uint64_t warmup = 1'000'000;
    std::uint64_t ops = 10'000'000;
    std::uint64_t seed = 42;
    unsigned core = 2;          // away from core 0, where the OS likes to live
    // Op mix (percent). add = 100 - cancel - cross. Default 50/40/10 per spec.
    unsigned cancel_pct = 40;
    unsigned cross_pct = 10;
    double   sigma = 30.0;      // stddev of the resting-price normal, in ticks
    const char* csv = nullptr;  // append percentile rows for analysis/plot_latency.py
    const char* label = nullptr;  // overrides impl name in CSV (scenario tag)
};

inline Args parse_args(int argc, char** argv) {
    Args a;
    for (int i = 1; i < argc; ++i) {
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : "0"; };
        if (std::strcmp(argv[i], "--warmup") == 0) a.warmup = std::strtoull(next(), nullptr, 10);
        else if (std::strcmp(argv[i], "--ops") == 0) a.ops = std::strtoull(next(), nullptr, 10);
        else if (std::strcmp(argv[i], "--seed") == 0) a.seed = std::strtoull(next(), nullptr, 10);
        else if (std::strcmp(argv[i], "--core") == 0) a.core = static_cast<unsigned>(std::strtoul(next(), nullptr, 10));
        else if (std::strcmp(argv[i], "--cancel-pct") == 0) a.cancel_pct = static_cast<unsigned>(std::strtoul(next(), nullptr, 10));
        else if (std::strcmp(argv[i], "--cross-pct") == 0) a.cross_pct = static_cast<unsigned>(std::strtoul(next(), nullptr, 10));
        else if (std::strcmp(argv[i], "--sigma") == 0) a.sigma = std::strtod(next(), nullptr);
        else if (std::strcmp(argv[i], "--csv") == 0) a.csv = next();
        else if (std::strcmp(argv[i], "--label") == 0) a.label = next();
    }
    return a;
}

enum class OpType : std::size_t { Add = 0, Cancel = 1, Cross = 2 };
inline constexpr const char* kOpNames[3] = {"add", "cancel", "cross"};

// Drives any engine exposing add_limit/add_market/cancel + tape().
// Book band is [0, 2^14); flow is anchored around mid 8000.
template <class Engine>
void run_bench(Engine& eng, const Args& a, const char* impl_name) {
    pin_to_core(a.core);
    Clock clock;

    const unsigned add_pct = a.cancel_pct + a.cross_pct <= 100
                                 ? 100 - a.cancel_pct - a.cross_pct : 0;
    std::printf("impl:        %s\n", impl_name);
    std::printf("cpu:         %s\n", cpu_brand().c_str());
    std::printf("timer:       %s\n", Clock::source());
    std::printf("tsc:         %.3f GHz calibrated\n", clock.ghz());
    std::printf("mix:         %u%% add / %u%% cancel / %u%% cross, prices ~ N(mid, %.0f ticks)\n",
                add_pct, a.cancel_pct, a.cross_pct, a.sigma);
    std::printf("ops:         %llu warmup + %llu measured, seed %llu, pinned to core %u\n\n",
                static_cast<unsigned long long>(a.warmup),
                static_cast<unsigned long long>(a.ops),
                static_cast<unsigned long long>(a.seed), a.core);

    std::mt19937_64 rng(a.seed);
    std::normal_distribution<double> price_noise(0.0, a.sigma);
    const std::uint64_t cancel_cut = a.cancel_pct;
    const std::uint64_t cross_cut = a.cancel_pct + a.cross_pct;

    std::vector<std::uint64_t> live;
    std::unordered_map<std::uint64_t, std::size_t> live_pos;
    live.reserve(1u << 21);
    live_pos.reserve(1u << 21);
    auto add_live = [&](std::uint64_t id) {
        live_pos[id] = live.size();
        live.push_back(id);
    };
    auto remove_live = [&](std::uint64_t id) {
        auto it = live_pos.find(id);
        if (it == live_pos.end()) return;
        live_pos[live.back()] = it->second;
        live[it->second] = live.back();
        live.pop_back();
        live_pos.erase(id);
    };

    LatencyHist hist[3];
    std::uint64_t next_id = 1;
    std::int64_t mid = 8000;
    constexpr std::int64_t kLo = 64, kHi = (1 << 14) - 64;
    std::uint64_t timed_ticks_total = 0;
    std::uint64_t trades_total = 0;
    std::size_t   live_peak = 0;  // high-water mark of resting orders

    const std::uint64_t total = a.warmup + a.ops;
    for (std::uint64_t i = 0; i < total; ++i) {
        const bool measured = i >= a.warmup;
        const std::uint64_t roll = rng() % 100;

        // ---- generate inputs (untimed) ----
        OpType type;
        Side side = (rng() & 1) ? Side::Bid : Side::Ask;
        std::int64_t px = 0;
        std::int64_t q = 1 + static_cast<std::int64_t>(rng() % 100);
        std::uint64_t cancel_id = 0;
        if (roll < cancel_cut && !live.empty()) {
            type = OpType::Cancel;
            cancel_id = live[static_cast<std::size_t>(rng() % live.size())];
        } else if (roll < cross_cut) {
            type = OpType::Cross;  // market order into the touch
        } else {
            type = OpType::Add;    // passive: behind or at the touch on own side
            const std::int64_t off = 1 + std::llabs(static_cast<std::int64_t>(price_noise(rng)));
            px = side == Side::Bid ? mid - off : mid + off;
            if (px < kLo) px = kLo;
            if (px > kHi) px = kHi;
        }

        // ---- timed region: exactly one engine call ----
        std::uint64_t t0, t1;
        bool rested = false;
        switch (type) {
        case OpType::Cancel:
            t0 = tsc_now();
            eng.cancel(OrderId{cancel_id});
            t1 = tsc_now();
            break;
        case OpType::Cross: {
            const OrderId id{next_id++};
            t0 = tsc_now();
            eng.add_market(id, side, Qty{q}, TimestampNs{static_cast<std::int64_t>(i)});
            t1 = tsc_now();
            break;
        }
        case OpType::Add:
        default: {
            const OrderId id{next_id++};
            t0 = tsc_now();
            const auto r = eng.add_limit(id, side, Price{px}, Qty{q},
                                         TimestampNs{static_cast<std::int64_t>(i)});
            t1 = tsc_now();
            rested = r.rested;
            if (rested) add_live(id.v);
            break;
        }
        }

        // ---- bookkeeping (untimed) ----
        if (type == OpType::Cancel) remove_live(cancel_id);
        const std::size_t rows = eng.tape().size();
        for (std::size_t k = 0; k < rows; ++k)
            remove_live(eng.tape()[k].maker_id.v);  // safe overshoot: partial makers stay live in book
        trades_total += rows;
        eng.drain_tape();  // bounded tape: capacity is kept, so no reallocation in timed regions
        if (live.size() > live_peak) live_peak = live.size();
        if (measured) {
            const std::uint64_t dt = t1 - t0;
            timed_ticks_total += dt;
            hist[static_cast<std::size_t>(type)].record(clock.to_ns(dt));
        }
        if ((i & 1023) == 0) {
            // Re-anchor the price process on the prevailing quotes.
            const auto* bb = eng.best_bid_price();
            const auto* ba = eng.best_ask_price();
            if (bb != nullptr && ba != nullptr) mid = (bb->v + ba->v) / 2;
        }
    }

    LatencyHist all;
    for (const auto& h : hist) all.merge(h);
    const double secs = static_cast<double>(clock.to_ns(timed_ticks_total)) * 1e-9;
    std::printf("%-8s %12s %9s %9s %9s %9s %12s\n",
                "op", "count", "p50", "p90", "p99", "p99.9", "max");
    auto row = [](const char* name, const LatencyHist& h) {
        std::printf("%-8s %12llu %7lluns %7lluns %7lluns %7lluns %10lluns\n", name,
                    static_cast<unsigned long long>(h.count()),
                    static_cast<unsigned long long>(h.percentile(0.50)),
                    static_cast<unsigned long long>(h.percentile(0.90)),
                    static_cast<unsigned long long>(h.percentile(0.99)),
                    static_cast<unsigned long long>(h.percentile(0.999)),
                    static_cast<unsigned long long>(h.max()));
    };
    for (std::size_t t = 0; t < 3; ++t) row(kOpNames[t], hist[t]);
    row("all", all);
    std::printf("\nthroughput:  %.2f M ops/sec (sum of timed regions only)\n",
                static_cast<double>(all.count()) / secs * 1e-6);
    std::printf("trades:      %llu executed, %llu resting at peak, %llu at end\n",
                static_cast<unsigned long long>(trades_total),
                static_cast<unsigned long long>(live_peak),
                static_cast<unsigned long long>(live.size()));
    eng.print_stats(live_peak);

    if (a.csv != nullptr) {
        std::FILE* f = std::fopen(a.csv, "a");
        if (f != nullptr) {
            const char* tag = a.label != nullptr ? a.label : impl_name;
            for (std::size_t t = 0; t < 3; ++t) {
                std::fprintf(f, "%s,%s,%llu,%llu,%llu,%llu,%llu,%llu\n", tag, kOpNames[t],
                             static_cast<unsigned long long>(hist[t].count()),
                             static_cast<unsigned long long>(hist[t].percentile(0.50)),
                             static_cast<unsigned long long>(hist[t].percentile(0.90)),
                             static_cast<unsigned long long>(hist[t].percentile(0.99)),
                             static_cast<unsigned long long>(hist[t].percentile(0.999)),
                             static_cast<unsigned long long>(hist[t].max()));
            }
            std::fclose(f);
        }
    }
}

} // namespace lob::bench
