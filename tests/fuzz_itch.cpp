// fuzz_itch.cpp -- the ITCH parser must never crash or read out of bounds on
// arbitrary input.
//
// Two build modes (selected by CMake):
//   * libFuzzer (Clang, -DLOB_FUZZ=ON): exposes LLVMFuzzerTestOneInput; the
//     fuzzer drives coverage-guided mutation. Run under ASan+UBSan in CI.
//   * fixed corpus (everywhere else): a self-contained main() that builds a
//     valid ITCH stream, then applies 10,000 random byte mutations (flips,
//     truncations, length-field corruption) and parses each. Still a real
//     test -- it runs in the default CTest suite on all three compilers.
//
// The handler is NullHandler: we are testing the PARSER's bounds safety, so we
// only care that run() returns, with consumed <= size, on any bytes at all.
#include "lob/itch/itch_encode.hpp"
#include "lob/itch/itch_parser.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>   // std::abort
#include <span>
#include <vector>

namespace {

// Parse arbitrary bytes; assert only the invariants that must hold for ANY
// input. Returns nothing -- a crash or sanitizer trap is the failure signal.
void exercise(const std::uint8_t* data, std::size_t size) {
    lob::itch::NullHandler h;
    std::span<const std::byte> sp(reinterpret_cast<const std::byte*>(data), size);
    const lob::itch::RunStats st = lob::itch::run(sp, h);
    // consumed must never exceed the input; if it did we'd have read OOB.
    if (st.consumed > size) std::abort();
}

} // namespace

#if defined(LOB_LIBFUZZER)

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    exercise(data, size);
    return 0;
}

#else

#include <cstdio>
#include <random>

namespace {

std::vector<std::byte> seed_stream() {
    using namespace lob::itch;
    std::vector<std::byte> buf;
    Encoder enc(buf);
    enc.add(SystemEvent{1, 0, 1, 'O'});
    enc.add(StockDirectory{1, 0, 2, make_stock("AAPL"), 100});
    enc.add(AddOrder{1, 0, 3, 42, 'B', 100, make_stock("AAPL"), 1000000, false, {}});
    enc.add(AddOrder{1, 0, 4, 43, 'S', 50, make_stock("AAPL"), 1000100, true, {'M','P','I','D'}});
    enc.add(OrderExecuted{1, 0, 5, 42, 30, 9});
    enc.add(OrderExecutedPrice{1, 0, 6, 42, 20, 10, 'Y', 1000000});
    enc.add(OrderCancel{1, 0, 7, 43, 25});
    enc.add(OrderReplace{1, 0, 8, 43, 44, 60, 1000200});
    enc.add(OrderDelete{1, 0, 9, 44});
    enc.add(Trade{1, 0, 10, 99, 'B', 500, make_stock("AAPL"), 2500000, 11});
    return buf;
}

} // namespace

int main() {
    const std::vector<std::byte> seed = seed_stream();
    std::mt19937_64 rng(0xF0F0);
    constexpr int kIterations = 10'000;

    for (int it = 0; it < kIterations; ++it) {
        std::vector<std::uint8_t> data(seed.size());
        for (std::size_t i = 0; i < seed.size(); ++i)
            data[i] = static_cast<std::uint8_t>(seed[i]);

        // Apply a handful of random corruptions per iteration.
        const int mutations = 1 + static_cast<int>(rng() % 16);
        for (int m = 0; m < mutations && !data.empty(); ++m) {
            switch (rng() % 3) {
                case 0:  // flip a random byte
                    data[rng() % data.size()] = static_cast<std::uint8_t>(rng() & 0xFF);
                    break;
                case 1:  // truncate at a random point
                    data.resize(rng() % (data.size() + 1));
                    break;
                case 2:  // corrupt a length prefix to a large value
                    if (data.size() >= 2) {
                        const std::size_t off = (rng() % (data.size() / 2)) * 2;
                        if (off + 1 < data.size()) {
                            data[off] = static_cast<std::uint8_t>(rng() & 0xFF);
                            data[off + 1] = static_cast<std::uint8_t>(rng() & 0xFF);
                        }
                    }
                    break;
            }
        }
        exercise(data.data(), data.size());
    }

    // Also fuzz purely random buffers, including empty and 1-byte inputs.
    for (int it = 0; it < kIterations; ++it) {
        const std::size_t n = rng() % 128;
        std::vector<std::uint8_t> data(n);
        for (auto& b : data) b = static_cast<std::uint8_t>(rng() & 0xFF);
        exercise(data.data(), data.size());
    }

    std::printf("[ OK ] fuzz_itch: %d mutated + %d random inputs parsed without crash/OOB\n",
                kIterations, kIterations);
    return 0;
}

#endif
