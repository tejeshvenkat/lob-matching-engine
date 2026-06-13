// clock.hpp -- TSC-based timestamping for the latency benchmarks.
//
// On x86 the cheapest monotonic-enough counter is the time-stamp counter:
// ~20 cycles to read versus ~25ns+ for a clock_gettime round trip. Reads are
// fenced with lfence so the CPU cannot reorder the surrounding measured work
// past the read (rdtsc alone is not serializing). The TSC frequency is NOT
// assumed: it is calibrated against std::chrono::steady_clock over 500ms at
// startup, and the calibration result is printed with every benchmark run.
//
// On non-x86 builds everything falls back to steady_clock and says so in the
// output -- numbers from the two sources are not directly comparable.
//
// Doubles appear here (ticks-per-ns ratio) and that is fine: the clock is
// measurement-only and feeds no value back into the matching path.
#pragma once

#include <chrono>
#include <cstdint>
#include <thread>

#if defined(_M_X64) || defined(_M_IX86)
#  include <intrin.h>
#  define LOB_HAVE_RDTSC 1
#elif defined(__x86_64__) || defined(__i386__)
#  include <x86intrin.h>
#  define LOB_HAVE_RDTSC 1
#else
#  define LOB_HAVE_RDTSC 0
#endif

namespace lob {

#if LOB_HAVE_RDTSC
inline std::uint64_t tsc_now() noexcept {
    _mm_lfence();          // retire preceding loads before reading the counter
    const std::uint64_t t = __rdtsc();
    _mm_lfence();          // keep subsequent work from drifting above the read
    return t;
}
#else
inline std::uint64_t tsc_now() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}
#endif

class Clock {
public:
    // Calibrates over `calib_ms` of wall time (default 500ms per the spec);
    // invariant TSC keeps counting through the sleep.
    explicit Clock(int calib_ms = 500) {
#if LOB_HAVE_RDTSC
        const auto w0 = std::chrono::steady_clock::now();
        const std::uint64_t c0 = tsc_now();
        std::this_thread::sleep_for(std::chrono::milliseconds(calib_ms));
        const std::uint64_t c1 = tsc_now();
        const auto w1 = std::chrono::steady_clock::now();
        const double ns = static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(w1 - w0).count());
        ns_per_tick_ = ns / static_cast<double>(c1 - c0);
#else
        (void)calib_ms;
        ns_per_tick_ = 1.0;  // fallback source already counts nanoseconds
#endif
    }

    [[nodiscard]] double ns_per_tick() const noexcept { return ns_per_tick_; }
    [[nodiscard]] double ghz() const noexcept { return 1.0 / ns_per_tick_; }

    [[nodiscard]] std::uint64_t to_ns(std::uint64_t ticks) const noexcept {
        return static_cast<std::uint64_t>(static_cast<double>(ticks) * ns_per_tick_);
    }

    [[nodiscard]] static constexpr const char* source() noexcept {
#if LOB_HAVE_RDTSC
        return "rdtsc (lfence-serialized, calibrated vs steady_clock)";
#else
        return "std::chrono::steady_clock (no TSC on this architecture)";
#endif
    }

private:
    double ns_per_tick_;
};

} // namespace lob
