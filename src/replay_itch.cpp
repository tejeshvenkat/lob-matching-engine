// replay_itch.cpp -- stream a NASDAQ ITCH 5.0 file through the order book.
//
//   replay_itch <file> <SYMBOL> [--base N] [--band N]
//
// Reads the file in 8 MiB chunks (so a 12 GiB day never lands in RAM), carrying
// any partial trailing message forward to the next chunk. Reconstructs the
// displayed book for one symbol (see itch_book_builder.hpp) and reports:
//   * parse + apply throughput (messages/sec, MiB/sec)
//   * final top-of-book snapshot and per-side depth
//   * the share-conservation cross-check (added == executed + cancelled +
//     deleted_remaining + resting)
//
// ITCH prices are fixed-point with 4 implied decimals; the book works in those
// integer ticks directly. --base/--band frame the price array (default base 0,
// band 2^21 ticks ~= $209.7150), and orders outside the band are counted and
// reported rather than silently dropped.
//
// No sample data is committed; see data/README.md for where to download a day.
#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#  define _CRT_SECURE_NO_WARNINGS 1  // std::fopen on a tool, not the engine
#endif

#include "lob/clock.hpp"
#include "lob/itch/itch_book_builder.hpp"
#include "lob/itch/itch_parser.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <vector>

namespace {

using namespace lob;

void print_depth(const BookSide& side, const char* label, double tick_to_dollars, int levels) {
    std::printf("  %s:\n", label);
    int shown = 0;
    side.for_each_level([&](const PriceLevel& lvl) {
        if (shown++ >= levels) return;
        std::printf("    %10.4f  x %8lld  (%lld orders)\n",
                    static_cast<double>(lvl.price.v) * tick_to_dollars,
                    static_cast<long long>(lvl.total_qty.v),
                    static_cast<long long>(lvl.order_count));
    });
    if (shown == 0) std::printf("    (empty)\n");
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s <itch_file> <SYMBOL> [--base N] [--band N]\n", argv[0]);
        return 2;
    }
    const char* path = argv[1];
    const char* symbol = argv[2];
    BookConfig cfg;
    cfg.base = Price{0};
    cfg.band = std::size_t{1} << 21;
    cfg.max_orders = std::size_t{1} << 22;
    for (int i = 3; i < argc; ++i) {
        if (std::strcmp(argv[i], "--base") == 0 && i + 1 < argc)
            cfg.base = Price{std::strtoll(argv[++i], nullptr, 10)};
        else if (std::strcmp(argv[i], "--band") == 0 && i + 1 < argc)
            cfg.band = std::strtoull(argv[++i], nullptr, 10);
    }

    std::FILE* f = std::fopen(path, "rb");
    if (f == nullptr) {
        std::fprintf(stderr, "error: cannot open '%s' (see data/README.md to download a sample)\n", path);
        return 1;
    }

    itch::BookBuilder builder(itch::make_stock(symbol), cfg);

    constexpr std::size_t kChunk = std::size_t{8} << 20;  // 8 MiB
    std::vector<std::byte> buf;
    buf.reserve(kChunk + 64);
    std::vector<std::byte> read_into(kChunk);

    std::uint64_t total_messages = 0, total_skipped = 0, total_bytes = 0;
    const Clock clock;
    const std::uint64_t t0 = tsc_now();

    for (;;) {
        const std::size_t got = std::fread(read_into.data(), 1, kChunk, f);
        if (got == 0) break;
        total_bytes += got;
        buf.insert(buf.end(), read_into.begin(), read_into.begin() + static_cast<std::ptrdiff_t>(got));

        const itch::RunStats st = itch::run(std::span<const std::byte>(buf.data(), buf.size()), builder);
        total_messages += st.messages;
        total_skipped += st.skipped;
        // Carry the unconsumed tail (a message straddling the chunk boundary).
        buf.erase(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(st.consumed));
    }
    std::fclose(f);

    const std::uint64_t t1 = tsc_now();
    const double secs = static_cast<double>(clock.to_ns(t1 - t0)) * 1e-9;

    std::printf("file:        %s\n", path);
    std::printf("symbol:      %s%s\n", symbol,
                builder.have_locate() ? "" : "  (NOT FOUND in Stock Directory -- book is empty)");
    std::printf("timer:       %s\n", Clock::source());
    std::printf("bytes:       %.2f MiB in %.3f s\n", static_cast<double>(total_bytes) / (1 << 20), secs);
    std::printf("throughput:  %.2f M msgs/sec, %.1f MiB/sec\n",
                static_cast<double>(total_messages) / secs * 1e-6,
                static_cast<double>(total_bytes) / (1 << 20) / secs);
    std::printf("messages:    %llu parsed, %llu skipped (unknown/short frames)\n",
                static_cast<unsigned long long>(total_messages),
                static_cast<unsigned long long>(total_skipped));
    if (buf.size() != 0)
        std::printf("warning:     %zu trailing bytes did not form a complete message\n", buf.size());

    constexpr double kTick = 1.0 / 10000.0;  // ITCH 4-implied-decimal price
    std::printf("\nfinal book (top 5 levels):\n");
    print_depth(builder.book().side(Side::Bid), "bids", kTick, 5);
    print_depth(builder.book().side(Side::Ask), "asks", kTick, 5);

    std::printf("\nshare ledger (cross-check):\n");
    std::printf("  added             %14llu\n", static_cast<unsigned long long>(builder.added()));
    std::printf("  executed (E+C)    %14llu\n", static_cast<unsigned long long>(builder.executed()));
    std::printf("  cancelled (X)     %14llu\n", static_cast<unsigned long long>(builder.cancelled()));
    std::printf("  deleted remaining %14llu\n", static_cast<unsigned long long>(builder.deleted_remaining()));
    std::printf("  resting (final)   %14llu\n", static_cast<unsigned long long>(builder.resting_shares()));
    std::printf("  -> added == executed+cancelled+deleted+resting : %s\n",
                builder.ledger_balances() ? "BALANCED" : "MISMATCH");
    std::printf("  hidden P trades   %14llu shares (non-displayed, no book change)\n",
                static_cast<unsigned long long>(builder.hidden_trade_shares()));
    if (builder.out_of_band() != 0 || builder.rejected() != 0 || builder.bad_ref() != 0)
        std::printf("  notes: %llu out-of-band, %llu rejected, %llu bad-ref (raise --band if many)\n",
                    static_cast<unsigned long long>(builder.out_of_band()),
                    static_cast<unsigned long long>(builder.rejected()),
                    static_cast<unsigned long long>(builder.bad_ref()));

    return builder.ledger_balances() ? 0 : 1;
}
