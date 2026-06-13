// bench_baseline.cpp -- same benchmark, textbook std::map book.
//
// Identical driver, identical seed/mix/price process as bench_book.cpp -- the
// only thing that changes is the data structure under test. The std::map +
// std::deque + std::unordered_map baseline is what most people write first;
// the gap between this and bench_book is exactly what the array+bitmap+arena
// design buys, measured rather than asserted.
#include "bench_common.hpp"
#include "baseline/map_book.hpp"

#include <cstddef>
#include <cstdio>
#include <vector>

namespace {

class BaselineAdapter {
public:
    explicit BaselineAdapter(const lob::EngineConfig& cfg) : book_(cfg) {}

    lob::ExecResult add_limit(lob::OrderId id, lob::Side s, lob::Price p, lob::Qty q, lob::TimestampNs ts) {
        return book_.add_limit(id, s, p, q, ts);
    }
    lob::ExecResult add_market(lob::OrderId id, lob::Side s, lob::Qty q, lob::TimestampNs ts) {
        return book_.add_market(id, s, q, ts);
    }
    lob::RejectReason cancel(lob::OrderId id) { return book_.cancel(id); }

    [[nodiscard]] const std::vector<lob::Trade>& tape() const noexcept { return book_.tape(); }
    void drain_tape() noexcept { book_.drain_tape(); }

    [[nodiscard]] const lob::Price* best_bid_price() noexcept { return book_.best_bid(); }
    [[nodiscard]] const lob::Price* best_ask_price() noexcept { return book_.best_ask(); }

    void print_stats(std::size_t live_peak) const {
        std::printf("idindex:     std::unordered_map (node-based, allocates per insert), "
                    "%zu resting at peak\n", live_peak);
    }

private:
    lob::baseline::MapBook book_;
};

} // namespace

int main(int argc, char** argv) {
    const lob::bench::Args args = lob::bench::parse_args(argc, argv);
    lob::EngineConfig cfg;
    cfg.book.base = lob::Price{0};
    cfg.book.band = std::size_t{1} << 14;
    cfg.book.max_orders = std::size_t{1} << 21;
    BaselineAdapter book(cfg);
    lob::bench::run_bench(book, args, "std::map baseline (lob::baseline::MapBook)");
    return 0;
}
