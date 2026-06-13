# lob-matching-engine

A price–time-priority **limit order book and matching engine** with
nanosecond-grade latency measurement, NASDAQ **ITCH 5.0** replay, deterministic
multi-threaded ingestion, and a **Sobol-QMC-optimized market-making
backtester** — written in C++20 with **zero third-party dependencies** (the
standard library only, including the test harness), and **every headline number
backed by a test or a benchmark you can re-run**.

```
                 producers (N threads)            single matching thread
        parse / generate orders                   owns the book exclusively
        ┌───────────┐ ┌───────────┐               ┌──────────────────────────┐
ITCH ─► │ producer  │ │ producer  │ ─┐            │  reorder buffer (by seq)  │
 5.0    └───────────┘ └───────────┘  │  Vyukov    │            │             │
        ┌───────────┐ ┌───────────┐  ├─► MPMC ───►│   commit in seq order    │
synth ─►│ producer  │ │ producer  │ ─┘  queue     │            ▼             │
        └───────────┘ └───────────┘   (lock-free) │   ┌──────────────────┐   │
                                                   │   │   OrderBook (L3) │   │
   bids ◄──────────── array of PriceLevel ─────────┼──►│  array + bitmap  │   │
                      + hierarchical bitmap        │   │  + id index      │   │
   asks ◄──────────── (countr_zero best level)     │   │  + order arena   │   │
                                                   │   └────────┬─────────┘   │
                                                   │            ▼  trade tape │
                                                   └──────────────────────────┘
                                                                │
                              backtester ◄─── quotes ◄── strategy (naive / A-S)
                              (queue-position fill model, metrics + bootstrap CIs,
                               Sobol-QMC parameter sweep)
```

The book itself is **header-only** (`include/lob/`); the `.cpp` files are tools
and tests. Prices and quantities are **integer ticks/shares — no floating point
anywhere on the matching path**. The matching thread is the **single writer** of
the book, so the book is never locked.

---

## Measured results

All numbers below were measured on an **Intel Core i5-8300H @ 2.30 GHz** (TSC
calibrated to 2.304 GHz), Windows 11, **MSVC 19.44, Release `/O2 /arch:AVX2`**.
**Results vary by machine** — every row lists the exact command to reproduce it
on yours. Captured values are also kept in
[`analysis/measured_results.md`](analysis/measured_results.md).

| Claim | Measured | Reproduce |
|---|---|---|
| Median add-order latency (array+bitmap book) | **122 ns** | `bench_book --warmup 1000000 --ops 10000000` |
| Median cancel latency | **74 ns** | same run |
| Array+bitmap vs `std::map` baseline, **shallow** book (add / cancel) | **1.9x / 4.0x** | `bench_book` then `bench_baseline`, same args |
| Array+bitmap vs `std::map` baseline, **deep** book (add / cancel) | **4.6x / 107x** | both tools `--cancel-pct 35 --cross-pct 2 --sigma 80` |
| Book invariants over 1,000,000 randomized ops | holds; **0 hot-path allocations** | `ctest -R test_book_invariants` |
| Matching semantics vs independent `std::map` oracle, 600k ops | **byte-identical** book + tape | `ctest -R test_matching_semantics` |
| ITCH parser: golden decode, round-trip, truncation, fuzz | no crash / no OOB on 20k mutated inputs | `ctest -R "test_itch_parser|fuzz_itch"` |
| Determinism: 1/2/4/8 producers × 100 trials | **identical** book hash + trade tape | `ctest -R test_determinism` |
| MPMC queue: 800k items, 8×8 threads | **exactly once** (per-item count + checksum) | `ctest -R test_mpmc` |
| Sobol L2-star discrepancy vs pseudo-random (d=4, N=1024) | **4.9x lower** | `ctest -R test_sobol` |
| Sobol-QMC vs MC integration error (N=512) | **9.0x lower RMSE** | `run_backtest --sweep 256` |
| Avellaneda-Stoikov vs naive: inventory variance | **~10x lower** (1,266 vs 12,810) | `run_backtest` |

### Latency, in detail

Both tools run the **same** synthetic-flow driver (`src/bench_common.hpp`) — same
seed, same op mix, same price process — so the only variable is the data
structure. Single thread, pinned to a core, `rdtsc` timer (lfence-serialized,
calibrated against `steady_clock`). Op inputs are generated outside the timed
region; each sample brackets exactly one engine call.

**Scenario A — default mix, shallow book** (50% add / 40% cancel / 10% cross,
~4.6k resting orders):

| op | array+bitmap p50 | `std::map` p50 | speedup | array p99 | `std::map` p99 |
|----|------|------|------|------|------|
| add    | 122 ns | 228 ns | 1.9x | 912 ns  | 1504 ns |
| cancel | 74 ns  | 296 ns | 4.0x | 944 ns  | 2496 ns |
| cross  | 122 ns | 244 ns | 2.0x | 1056 ns | 2016 ns |

**Scenario B — add-heavy, deep book** (63% add / 35% cancel / 2% cross, ~1.17M
resting orders):

| op | array+bitmap p50 | `std::map` p50 | speedup | array p99 | `std::map` p99 |
|----|------|------|------|------|------|
| add    | 148 ns | 688 ns    | 4.6x  | 1056 ns | 4480 ns    |
| cancel | 244 ns | 26,112 ns | **107x** | 1952 ns | 286,720 ns |
| cross  | 196 ns | 912 ns    | 4.7x  | 1760 ns | 7808 ns    |

The gap is small when the book is shallow (a `std::map` of ~60 price levels is
cheap) and enormous when it is deep: the textbook `std::map<Price,
std::deque<Order>>` must **linearly scan the price level's deque** (~2,400 orders
deep here) to find the order to cancel, because `std::deque` has no O(1) interior
erase. The intrusive doubly-linked list unlinks in O(1) via the order's own
hooks. (The array book's own cancel rises from 74 ns to 244 ns purely from cache
misses on a 1.17M-order arena — the *work* stays O(1).)

![latency percentiles](analysis/latency.png)

---

## Design decisions

### Why integer ticks, never floating point
Prices are compared for exact equality (level lookup, crossing tests) and used
as array indices; quantities are summed and conserved. Floating point breaks
both: `0.1` has no binary representation, accumulated arithmetic drifts, and two
"equal" prices can differ in the last ulp. So `Price` and `Qty` are `int64_t`
strong typedefs (`include/lob/types.hpp`) — every comparison is exact and there
is nothing to round. Doubles are *quarantined* to the backtester's analytics
(σ, Sharpe), which never feed a price back into matching.

### Why intrusive lists + a hierarchical bitmap, not `std::map`
- **Price levels** are a contiguous array indexed by `price - base`: finding a
  level is one subtraction, not a tree descent. A **64-ary hierarchical bitmap**
  (`std::countr_zero`/`countl_zero`) finds the best non-empty level in a fixed
  3 loads + 3 bit-scans, and a cached best-index makes the common case a single
  comparison.
- Each **order** is a node of an **intrusive doubly-linked FIFO** at its level:
  insert-at-tail, cancel-arbitrary, and match-from-head are all O(1) with no
  allocation, via the order's own `prev`/`next`/`level` hooks.
- Orders live in a **pre-sized arena + free list** (`order.hpp`); the book holds
  raw `Order*` into it, so it never reallocates and the hot path does **zero heap
  allocation** after construction (verified by a counting `operator new` in
  `test_book_invariants`).
- The `OrderId → Order*` index is a **flat open-addressing table**, *not*
  `std::unordered_map`, precisely so that inserts don't heap-allocate per order.
  It is sized at 2× capacity (load factor capped at 0.5; measured peak 0.279 in
  the deep benchmark).

The measured payoff is the speedup table above (up to 107x on cancel at depth).

### Why a single-writer matching thread
N producer threads parse/generate orders and push them into a lock-free MPMC
queue; **exactly one matching thread** pops and owns the book. Because only one
thread ever touches the book, **the book needs no lock** — there is no concurrent
access to guard. This mirrors real exchange architecture (ingestion fans out,
one sequencer commits a total order) and keeps the hot path free of atomics
entirely.

**Determinism** despite concurrency: each message carries a sequence number
assigned before it is handed to a producer. Producers race to enqueue in any
order, but the matching thread **commits strictly in sequence order** via a
reorder buffer. So the book sees `0,1,2,…` regardless of producer count or
scheduling — `test_determinism` confirms byte-identical book hash and trade tape
across 1/2/4/8 producers over 100 trials.

### Why acquire/release suffices for the Vyukov MPMC queue
All cross-thread happens-before is carried by each cell's `sequence` stamp: a
producer publishes its payload with a **release** store to `sequence`, and a
consumer reads that payload only after an **acquire** load of the same
`sequence` (symmetrically when freeing a cell). The shared enqueue/dequeue
position counters move with **relaxed** compare-exchange — they need atomicity,
not ordering, because the per-cell sequence already establishes the ordering.
So there is **no `seq_cst` anywhere** on the queue path. ABA is structurally
impossible: `sequence` is a monotonically increasing 64-bit generation stamp, so
a recycled slot is never mistaken for an earlier occupant. Cells and the two
counters are cache-line aligned to avoid false sharing. (Ported from my
*anytime-scheduler* project; `test_mpmc` runs it under ThreadSanitizer in CI.)

---

## Matching semantics

Supported: `add_limit`, `add_market`, `cancel`, `modify`. Each rule has a test
in `test_matching_semantics`, and a randomized stream is checked against an
**independent `std::map` re-implementation** (`baseline/map_book.hpp`) — two
implementations agreeing on 600k operations (byte-identical book + tape) is the
correctness evidence.

1. **Price–time priority** — better price first; strict FIFO within a level.
2. A crossing limit executes up to its limit, then rests the remainder.
3. Market orders take available liquidity; the remainder is cancelled (never
   rests).
4. `modify` that **reduces** qty keeps queue position; a **price change or qty
   increase loses** position (cancel + re-add — the classic interview nuance).
5. **Self-trade prevention** (optional): cancel-oldest — the stale resting quote
   is presumed dead, the newer order carries current intent; no trade prints.
6. Every fill emits `Trade{maker, taker, price, qty, ts}`; **trade price is
   always the resting (maker) price**.

Tested edge cases: partial fills across multiple levels, cancel of a
filled order (rejected, book unchanged), modify of a missing order (rejected),
zero/negative qty (rejected at the boundary), a crossing order that exhausts an
entire side.

---

## ITCH 5.0 ingestion

Packed big-endian message structs for **S, R, A, F, E, C, X, D, U, P**; other
types are skipped by their framed length. The parser reads each field directly
from the input with `memcpy` + a portable C++20 byte-swap (so it is
**UBSan-clean** on any architecture — `std::byteswap` is C++23) and is fully
bounds-checked: a truncated or malformed frame is reported, never read past.
`fuzz_itch` confirms no crash / no OOB across 20k mutated and random inputs
(libFuzzer under Clang in CI; a self-driven corpus elsewhere).

`replay_itch` reconstructs the displayed book for one symbol from a full-day
file in 8 MiB chunks (carrying partial messages across boundaries) and prints
throughput, top-of-book, and a **share-conservation cross-check**
(`added == executed + cancelled + deleted + resting`). No data is committed; see
[`data/README.md`](data/README.md) to download a NASDAQ sample day.

---

## Backtester (market-making)

A conservative **queue-position fill model** (`backtest/fill_model.hpp`):
strategy quotes are virtual orders; a quote fills when the market trades
*through* its price, or trades *at* its price once cumulative volume exceeds the
queue that was ahead when it joined. Repricing resets queue position (same rule
the real engine enforces in `modify`).

Two strategies: a fixed-spread `naive_mm` baseline and inventory-aware
**`avellaneda_stoikov`** (reservation price `r = s − q·γ·σ²·(T−t)`, optimal
spread `δ = γ·σ²·(T−t) + (2/γ)·ln(1+γ/κ)`; Avellaneda & Stoikov 2008). On one
seeded session **A-S cuts inventory variance ~10x (1,266 vs 12,810) and max
drawdown ~2.7x** versus naive, trading some gross PnL for risk-adjusted return.

> **Honesty note.** The headline backtest runs on a **synthetic** market (a
> Gaussian mid random walk with Poisson aggressor flow that leans with the
> impending move, i.e. adverse selection), **not a real ITCH tape**, so it is
> reproducible without shipping gigabytes of data. The fill model, strategies,
> and metrics are the same code that would consume an ITCH-derived event stream.
> **Known biases:** no market impact, no signal→quote latency, optimistic
> own-priority (late joiners are assumed behind us), aggressor volume transacts
> at the touch. Absolute Sharpe is inflated by the model's simplicity — **the
> strategy-vs-strategy comparison on the same path is the result, not the
> absolute level.** Every Sharpe is reported with a **95% moving-block bootstrap
> CI** (block length `⌈n^(1/3)⌉`, to preserve the short-range autocorrelation of
> per-minute MM PnL); **no backtest number appears without its CI**.

### Sobol QMC parameter optimization
The 5-D parameter cube (γ, κ, quote_size, inventory_cap, requote threshold) is
swept with a from-scratch **Sobol low-discrepancy sequence** (Joe–Kuo direction
numbers, `backtest/sobol.hpp`, ported from my *lowrank-quadrature* project).
Because Sobol fills the
cube far more evenly than pseudo-random points (its L2-star discrepancy is 4.9x
lower at N=1024, `test_sobol`), it estimates the mean objective with **~9x lower
RMSE than Monte Carlo at N=512**, and the advantage *grows* with N — the
`(log N)^d/N` vs `1/√N` convergence gap:

| N | Sobol RMSE | PRNG RMSE | MC / QMC |
|---|---|---|---|
| 16  | 145.21 | 143.77 | 0.99x |
| 64  | 25.56  | 91.68  | 3.59x |
| 256 | 6.86   | 45.94  | 6.70x |
| 512 | 4.07   | 36.77  | 9.03x |

---

## Build & run

Requires CMake ≥ 3.20 and a C++20 compiler. `-march=native` / `/arch:AVX2` is
enabled for Release **for benchmarking only** (`-DLOB_NATIVE=OFF` for portable
builds).

```sh
# Pick a preset (see CMakePresets.json): msvc-release, gcc-release, clang-release,
# msvc-debug, gcc-debug-san, clang-debug-san, clang-tsan
cmake --preset gcc-release
cmake --build --preset gcc-release
ctest --preset gcc-release          # all 8 suites

# Without presets (any compiler):
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++ -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# Benchmarks and tools
./build/bench_book  --warmup 1000000 --ops 10000000
./build/bench_baseline --warmup 1000000 --ops 10000000
./build/run_backtest                 # naive vs Avellaneda-Stoikov
./build/run_backtest --sweep 256     # Sobol-QMC vs pseudo-random
./build/replay_itch data/<day>.NASDAQ_ITCH50 AAPL --base 1000000 --band 2000000
```

Sanitizers: `gcc-debug-san` / `clang-debug-san` build with ASan+UBSan,
`clang-tsan` with ThreadSanitizer. CI (`.github/workflows/ci.yml`) runs the full
matrix — {GCC, Clang, MSVC} × {Debug+sanitizers, Release} — plus a dedicated
TSan job for the queues/determinism and a 60-second libFuzzer run, and prints
(never asserts) the mini-benchmark numbers.

> **Verification.** The full suite has been run green on all three compiler
> families locally:
> | Toolchain | Build | Tests |
> |---|---|---|
> | MSVC 19.44 | Release `/W4 /WX`, and `LOB_NATIVE=OFF` | 8/8 pass |
> | MSVC 19.44 | Debug + AddressSanitizer | 8/8 pass |
> | GCC 14.3 | `-Wall -Wextra -Wpedantic -Werror -O2` | 8/8 pass |
> | GCC 14.3 | `-fsanitize=address,undefined` (halt-on-error) | 8/8 pass |
> | GCC 14.3 | `-fsanitize=thread` | queues + determinism clean |
> | Clang 19.1 | `-Wall -Wextra -Wpedantic -Werror -O2` | 8/8 pass |
>
> GCC/Clang were exercised in their official Docker images via
> [`ci_local.sh`](ci_local.sh) (which reproduces the table — see its header for
> the exact `docker run` commands); ThreadSanitizer needs `vm.mmap_rnd_bits=28`
> (or `setarch -R`) on recent kernels to place its shadow — the CI lowers that on
> the ubuntu-24.04 runners. The same matrix runs on every push via
> `.github/workflows/ci.yml`.

---

## Test plan

| Suite | Proves |
|---|---|
| `test_book_invariants` | 1M ops: uncrossed at rest, cached aggregates = recomputed, id index consistent, zero hot-path allocation |
| `test_matching_semantics` | every rule + edge case, and a 600k-op match against the independent `std::map` oracle |
| `test_itch_parser` | golden raw-byte decode, round-trip all types, truncation at every length, end-to-end book reconstruction |
| `test_determinism` | identical book hash + trade tape across 1/2/4/8 producers, 100 trials |
| `test_mpmc` | 800k items 8×8 exactly-once (count + checksum); SPSC FIFO; TSan-clean |
| `test_sobol` | exact prefixes, (t,m,s)-net property dims 1–6, L2-star discrepancy vs PRNG |
| `test_backtest` | queue-position fill rules, Sharpe/drawdown/bootstrap-CI, A-S inventory control |
| `fuzz_itch` | no crash / no OOB on mutated input (ASan+UBSan) |

The test harness is a **~40-line hand-rolled header** (`tests/test.hpp`), not
GoogleTest, to keep the zero-dependency claim true for the tests as well.

---

## Repository layout

```
include/lob/        order, price_level, book_side (array+bitmap), order_book,
                    matching_engine, flat_hash, clock (rdtsc), hist, mpmc/spsc
                    queues, pipeline, itch/ (messages, parser, encoder, builder)
baseline/           map_book.hpp — textbook std::map book (benchmark + oracle)
backtest/           strategy, naive_mm, avellaneda_stoikov, fill_model, sobol,
                    metrics, market, backtester, run_backtest
src/                replay_itch, bench_book, bench_baseline
tests/              the 8 suites + test.hpp
analysis/           plot_latency.py (matplotlib, non-core), measured_results.md
```

`analysis/plot_latency.py` is the **only** Python and the only place matplotlib
appears; it plots benchmark CSVs and is not part of the engine.

---

## References

- M. Avellaneda & S. Stoikov, *High-frequency trading in a limit order book*,
  Quantitative Finance 8(3), 2008.
- NASDAQ, *TotalView-ITCH 5.0* specification.
- D. Vyukov, *Bounded MPMC queue* (1024cores.net).
- S. Joe & F. Y. Kuo, *Constructing Sobol sequences with better two-dimensional
  projections*, SIAM J. Sci. Comput. 30(5), 2008.
- P. Hall, J. Horowitz & B.-Y. Jing, *On blocking rules for the bootstrap with
  dependent data*, Biometrika 82(3), 1995 (block-length choice).

## License

MIT — see [LICENSE](LICENSE).
