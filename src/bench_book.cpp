// bench_book.cpp -- latency benchmark for the array+bitmap matching engine.
//
// Runs the shared synthetic-flow driver (src/bench_common.hpp) over the real
// MatchingEngine. The sister tool bench_baseline.cpp runs the identical driver
// over the std::map baseline; comparing their output is the README's speedup
// claim. A tiny adapter adds the two query hooks the driver needs
// (best-price-as-value, end-of-run stats) without putting bench-only methods
// on the production class.
#include "bench_common.hpp"
#include "lob/matching_engine.hpp"

#include <cstddef>
#include <cstdio>
#include <vector>

namespace {

class EngineAdapter {
public:
    explicit EngineAdapter(const lob::EngineConfig& cfg) : eng_(cfg) {}

    lob::ExecResult add_limit(lob::OrderId id, lob::Side s, lob::Price p, lob::Qty q, lob::TimestampNs ts) {
        return eng_.add_limit(id, s, p, q, ts);
    }
    lob::ExecResult add_market(lob::OrderId id, lob::Side s, lob::Qty q, lob::TimestampNs ts) {
        return eng_.add_market(id, s, q, ts);
    }
    lob::RejectReason cancel(lob::OrderId id) { return eng_.cancel(id); }

    [[nodiscard]] const std::vector<lob::Trade>& tape() const noexcept { return eng_.tape(); }
    void drain_tape() noexcept { eng_.drain_tape(); }

    [[nodiscard]] const lob::Price* best_bid_price() noexcept { return price_of(eng_.book().best_bid()); }
    [[nodiscard]] const lob::Price* best_ask_price() noexcept { return price_of(eng_.book().best_ask()); }

    void print_stats(std::size_t live_peak) const {
        const auto& idx = eng_.book().id_index();
        const double peak_lf = idx.capacity() == 0 ? 0.0
            : static_cast<double>(live_peak) / static_cast<double>(idx.capacity());
        std::printf("idindex:     open-addressing, %zu slots, peak load factor %.3f "
                    "(capped at 0.5 by construction)\n", idx.capacity(), peak_lf);
    }

private:
    static const lob::Price* price_of(const lob::PriceLevel* lvl) noexcept {
        return lvl == nullptr ? nullptr : &lvl->price;
    }
    lob::MatchingEngine eng_;
};

} // namespace

int main(int argc, char** argv) {
    const lob::bench::Args args = lob::bench::parse_args(argc, argv);
    lob::EngineConfig cfg;
    cfg.book.base = lob::Price{0};
    cfg.book.band = std::size_t{1} << 14;
    cfg.book.max_orders = std::size_t{1} << 21;   // headroom for the resting-order high-water mark
    cfg.tape_reserve = std::size_t{1} << 16;
    EngineAdapter eng(cfg);
    lob::bench::run_bench(eng, args, "array+bitmap (lob::MatchingEngine)");
    return 0;
}
