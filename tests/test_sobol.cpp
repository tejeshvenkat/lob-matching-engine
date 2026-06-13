// test_sobol.cpp -- Sobol sequence correctness.
//
//   * exact prefixes: dims 1 and 2 (Gray-code / Antonov-Saleev order) against
//     hand-verified values; the first point is the origin.
//   * (t,m,s)-net property: for dims 1..6, the first 2^m points fall one-per-bin
//     into the 2^m equal subintervals -- the defining property of correct
//     Joe-Kuo direction numbers (a wrong direction number breaks it). Also the
//     2-D net: one point per cell of a 2^a x 2^b grid.
//   * star discrepancy: L2-star (Warnock) of Sobol points is far below a
//     pseudo-random cloud of the same size -- the reason QMC beats MC.
//   * digital shift: scrambling stays in [0,1) and preserves the net property
//     while moving off the origin.
#include "backtest/sobol.hpp"
#include "test.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

using lob::bt::Sobol;

namespace {

// Gray-code Sobol, dimension 1 (van der Corput basis) and dimension 2, first 8
// points -- computed by hand from the direction-number recurrence.
constexpr double kDim1[8] = {0.0, 0.5, 0.75, 0.25, 0.375, 0.875, 0.625, 0.125};
constexpr double kDim2[8] = {0.0, 0.5, 0.25, 0.75, 0.375, 0.875, 0.125, 0.625};

bool net_property_1d(Sobol& s, int dim, int which, int m) {
    // First 2^m points must hit each of the 2^m bins [k/2^m,(k+1)/2^m) once.
    const int bins = 1 << m;
    std::vector<int> count(static_cast<std::size_t>(bins), 0);
    std::vector<double> pt(static_cast<std::size_t>(dim));
    for (int i = 0; i < bins; ++i) {
        s.next(pt.data());
        const int b = static_cast<int>(pt[static_cast<std::size_t>(which)] * bins);
        if (b < 0 || b >= bins) return false;
        if (++count[static_cast<std::size_t>(b)] > 1) return false;
    }
    return true;
}

} // namespace

TEST(exact_prefix_dims_1_and_2) {
    Sobol s(6);
    double pt[6];
    for (int i = 0; i < 8; ++i) {
        s.next(pt);
        CHECK(std::abs(pt[0] - kDim1[i]) < 1e-12);
        CHECK(std::abs(pt[1] - kDim2[i]) < 1e-12);
    }
    Sobol s0(6);
    s0.next(pt);
    for (int j = 0; j < 6; ++j) CHECK(pt[j] == 0.0);  // unscrambled starts at origin
}

TEST(all_points_in_unit_cube) {
    Sobol s(6, /*scramble*/777);
    double pt[6];
    for (int i = 0; i < 5000; ++i) {
        s.next(pt);
        for (int j = 0; j < 6; ++j) { CHECK(pt[j] >= 0.0); CHECK(pt[j] < 1.0); }
    }
}

TEST(net_property_each_dimension_1_to_6) {
    for (int dim = 1; dim <= 6; ++dim) {
        for (int which = 0; which < dim; ++which) {
            for (int m = 1; m <= 10; ++m) {   // up to 1024 points
                Sobol s(dim);
                CHECK(net_property_1d(s, dim, which, m));
            }
        }
    }
}

TEST(two_dimensional_net_one_point_per_cell) {
    // First 2^(a+b) points project to a 2^a x 2^b grid with one point per cell,
    // for the first two coordinates. (Sobol is a (0,2)-sequence in base 2.)
    const int a = 5, b = 5;            // 32 x 32 grid, 1024 points
    const int na = 1 << a, nb = 1 << b;
    Sobol s(2);
    std::vector<int> cell(static_cast<std::size_t>(na * nb), 0);
    double pt[2];
    bool ok = true;
    for (int i = 0; i < na * nb; ++i) {
        s.next(pt);
        const int ca = static_cast<int>(pt[0] * na);
        const int cb = static_cast<int>(pt[1] * nb);
        if (++cell[static_cast<std::size_t>(ca * nb + cb)] > 1) ok = false;
    }
    CHECK(ok);
}

namespace {
// Warnock's closed form for the (squared) L2 star discrepancy of N points in
// [0,1)^d. O(N^2 d); fine for the sizes here.
double l2_star_discrepancy_sq(const std::vector<std::vector<double>>& pts, int d) {
    const std::size_t N = pts.size();
    const double n = static_cast<double>(N);
    double term2 = 0.0;
    for (const auto& p : pts) {
        double prod = 1.0;
        for (int j = 0; j < d; ++j) prod *= (1.0 - p[static_cast<std::size_t>(j)] * p[static_cast<std::size_t>(j)]);
        term2 += prod;
    }
    double term3 = 0.0;
    for (std::size_t i = 0; i < N; ++i) {
        for (std::size_t k = 0; k < N; ++k) {
            double prod = 1.0;
            for (int j = 0; j < d; ++j)
                prod *= (1.0 - std::max(pts[i][static_cast<std::size_t>(j)], pts[k][static_cast<std::size_t>(j)]));
            term3 += prod;
        }
    }
    return std::pow(3.0, -d) - (std::pow(2.0, 1.0 - d) / n) * term2 + term3 / (n * n);
}
} // namespace

TEST(star_discrepancy_beats_pseudorandom) {
    constexpr int d = 4;
    constexpr int N = 1024;  // power of two: Sobol is at its best

    Sobol s(d, /*scramble*/2024);  // randomized to avoid the origin point
    std::vector<std::vector<double>> sob(N, std::vector<double>(d));
    for (int i = 0; i < N; ++i) s.next(sob[static_cast<std::size_t>(i)].data());
    const double sob_disc = std::sqrt(l2_star_discrepancy_sq(sob, d));

    // Average pseudo-random discrepancy over several seeds for a stable baseline.
    double prng_mean = 0.0;
    constexpr int kSeeds = 5;
    for (int seed = 0; seed < kSeeds; ++seed) {
        std::mt19937_64 rng(static_cast<std::uint64_t>(1000 + seed));
        std::uniform_real_distribution<double> u(0.0, 1.0);
        std::vector<std::vector<double>> rnd(N, std::vector<double>(d));
        for (int i = 0; i < N; ++i)
            for (int j = 0; j < d; ++j) rnd[static_cast<std::size_t>(i)][static_cast<std::size_t>(j)] = u(rng);
        prng_mean += std::sqrt(l2_star_discrepancy_sq(rnd, d));
    }
    prng_mean /= kSeeds;

    std::printf("    L2* discrepancy (d=%d, N=%d): Sobol %.3e, pseudo-random %.3e (%.1fx lower)\n",
                d, N, sob_disc, prng_mean, prng_mean / sob_disc);
    CHECK(sob_disc < prng_mean);            // Sobol must win...
    CHECK(sob_disc < 0.5 * prng_mean);      // ...and by a clear margin
}

TEST(scramble_differs_but_stays_equidistributed) {
    Sobol plain(3);
    Sobol shifted(3, /*scramble*/12345);
    double a[3], b[3];
    plain.next(a); shifted.next(b);
    bool any_diff = false;
    for (int j = 0; j < 3; ++j) if (std::abs(a[j] - b[j]) > 1e-9) any_diff = true;
    CHECK(any_diff);   // digital shift moves the points (in particular off origin)

    // A digitally shifted Sobol net is still a net: bins still hit once each.
    Sobol s(3, /*scramble*/999);
    CHECK(net_property_1d(s, 3, 0, 8));
}
