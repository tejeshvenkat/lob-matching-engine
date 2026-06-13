<!-- Captured benchmark output. The README quotes these; regenerate with the
     commands shown. Machine: Intel Core i5-8300H @ 2.30 GHz (TSC 2.304 GHz),
     Windows 11, MSVC 19.44 Release /O2 /arch:AVX2. Numbers vary by machine. -->

# Latency: array+bitmap engine vs std::map baseline

Per-op latency in nanoseconds. Single thread pinned to core 2, rdtsc timer
(lfence-serialized, calibrated vs steady_clock over 500 ms). The two tools run
the identical synthetic-flow driver, same seed, same op stream.

## Scenario A — default mix, shallow book (~4.6k resting orders)

Mix 50% add / 40% cancel / 10% cross, prices ~ N(mid, 30 ticks), 1M warmup + 10M measured.

```
cmake --build --preset msvc-release --target bench_book bench_baseline
build/msvc-release/bench_book      --warmup 1000000 --ops 10000000
build/msvc-release/bench_baseline  --warmup 1000000 --ops 10000000
```

| op     | array p50 | map p50 | speedup | array p99 | map p99 |
|--------|-----------|---------|---------|-----------|---------|
| add    | 122 ns    | 228 ns  | 1.9x    | 912 ns    | 1504 ns |
| cancel | 74 ns     | 296 ns  | 4.0x    | 944 ns    | 2496 ns |
| cross  | 122 ns    | 244 ns  | 2.0x    | 1056 ns   | 2016 ns |
| all    | 118 ns    | 264 ns  | 2.2x    | 912 ns    | 1952 ns |

Throughput: 6.34 vs 2.52 M ops/sec (2.5x). Peak id-index load factor 0.001.

When the book is shallow, std::map's tree is only ~12 levels deep and the
per-level deque holds few orders, so its asymptotic disadvantage barely shows.

## Scenario B — add-heavy, deep book (~1.17M resting orders)

Mix 63% add / 35% cancel / 2% cross, prices ~ N(mid, 80 ticks), 500k warmup + 4M measured.

```
build/msvc-release/bench_book      --warmup 500000 --ops 4000000 --cancel-pct 35 --cross-pct 2 --sigma 80
build/msvc-release/bench_baseline  --warmup 500000 --ops 4000000 --cancel-pct 35 --cross-pct 2 --sigma 80
```

| op     | array p50 | map p50    | speedup | array p99 | map p99    |
|--------|-----------|------------|---------|-----------|------------|
| add    | 148 ns    | 688 ns     | 4.6x    | 1056 ns   | 4480 ns    |
| cancel | 244 ns    | 26,112 ns  | 107x    | 1952 ns   | 286,720 ns |
| cross  | 196 ns    | 912 ns     | 4.7x    | 1760 ns   | 7808 ns    |
| all    | 196 ns    | 1056 ns    | 5.4x    | 1376 ns   | 176,128 ns |

Throughput: 3.66 vs 0.06 M ops/sec (61x). Peak id-index load factor 0.279.

Cancel is 107x faster at depth: the textbook std::map+deque baseline must
linearly scan the price level's deque (~2400 orders deep here) to find the
order to erase, because deque does not support O(1) removal of an interior
element and its iterators are invalidated by neighbouring erases. The intrusive
doubly-linked list unlinks in O(1) via the order's own hooks. The array book's
cancel rises from 74 ns (shallow) to 244 ns only because a random order in a
1.17M-order arena is a near-guaranteed cache miss — the *work* is still O(1).

## Headline (Scenario A, the spec's default mix)

- Median add-order latency: **122 ns** (target: well under 1 µs). ✓
- Array+bitmap book is 1.9–4.0x faster than std::map at shallow depth,
  4.6–107x faster at realistic depth.

# Backtester (synthetic market, seed 2026; see market.hpp honesty note)

One 390-minute session, mid random walk (sigma 1 tick/step) with adverse
selection (flow leans with the impending move). `build/.../run_backtest`.

| strategy            | PnL     | Sharpe (annualized) | 95% CI            | max DD | inventory var | fill rate |
|---------------------|---------|---------------------|-------------------|--------|---------------|-----------|
| naive_mm            | 241,892 | 220.6               | [173.9, 280.2]    | 5,446  | 12,810        | 0.637     |
| avellaneda_stoikov  | 145,099 | 374.6               | [271.2, 666.6]    | 2,033  | 1,266         | 0.610     |

Avellaneda-Stoikov cuts **inventory variance ~10x** (1,266 vs 12,810) and **max
drawdown ~2.7x** (2,033 vs 5,446) versus the fixed-spread baseline, trading some
gross PnL for a higher, less risky Sharpe. (Sharpe magnitudes are inflated by
the synthetic market's simplicity -- the strategy-vs-strategy comparison on the
same path is the result, not the absolute level. Annualization: per-minute
Sharpe x sqrt(390*252).)

# Sobol QMC vs pseudo-random parameter sweep

5-D parameter cube (gamma, kappa, quote_size, inventory_cap, requote), 30-min
path, objective = Sharpe - 0.01*|terminal inventory|. `run_backtest --sweep 256`.

Mean-objective integration error vs an 8192-point reference, 24 randomizations:

| N   | Sobol RMSE | PRNG RMSE | MC/QMC |
|-----|------------|-----------|--------|
| 16  | 145.21     | 143.77    | 0.99x  |
| 32  | 35.78      | 95.84     | 2.68x  |
| 64  | 25.56      | 91.68     | 3.59x  |
| 128 | 12.48      | 64.76     | 5.19x  |
| 256 | 6.86       | 45.94     | 6.70x  |
| 512 | 4.07       | 36.77     | 9.03x  |

QMC error falls faster than MC (the gap widens with N: ~(log N)^d/N vs
1/sqrt(N)). Best objective found at N=256 over 24 randomizations: Sobol
3433.9 +/- 213.9 vs pseudo-random 3390.8 +/- 288.8 -- QMC finds a marginally
better optimum with lower dispersion.

L2-star discrepancy (test_sobol, d=4, N=1024): Sobol 1.32e-3 vs pseudo-random
6.44e-3 (4.9x lower) -- the geometric reason QMC wins above.
