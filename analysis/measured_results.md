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
