// sobol.hpp -- Sobol low-discrepancy sequence (Joe-Kuo direction numbers).
//
// Ported from my lowrank-quadrature project's qmc.py. A Sobol sequence fills
// [0,1)^d far more evenly than pseudo-random points -- its star discrepancy is
// O((log N)^d / N) versus O(N^{-1/2}) for Monte Carlo -- so a QMC parameter
// sweep concentrates samples where a random sweep leaves clusters and gaps.
//
// Construction (Sobol / Antonov-Saleev Gray code):
//   * each dimension has 32-bit direction numbers V[k] built from a primitive
//     polynomial and odd initial integers (Joe-Kuo table below; dim 1 is the
//     van der Corput basis);
//   * point i is obtained from point i-1 by a single XOR with V[c], where c is
//     the number of trailing one-bits of i-1 -- so each point costs O(d) integer
//     XORs and nothing else.
// An optional per-dimension digital shift (Cranley-Patterson) gives randomized
// QMC for error bars and moves the sequence off the origin.
//
// std-only, no third-party code; verified against published values in test_sobol.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

namespace lob::bt {

class Sobol {
public:
    static constexpr int kMaxDim = 13;
    static constexpr int kBits = 32;

    // scramble_seed == 0 => unshifted sequence (starts at the origin);
    // nonzero => randomized digital shift seeded by it.
    explicit Sobol(int dim, std::uint32_t scramble_seed = 0) : d_(dim) {
        build_directions();
        state_.assign(static_cast<std::size_t>(d_), 0);
        shift_.assign(static_cast<std::size_t>(d_), 0);
        if (scramble_seed != 0) {
            std::mt19937 rng(scramble_seed);
            for (int j = 0; j < d_; ++j) shift_[static_cast<std::size_t>(j)] = rng();
        }
    }

    // Fill out[0..d-1] with the next point of the sequence.
    void next(double* out) {
        if (i_ != 0) {
            std::uint64_t v = i_ - 1;
            int c = 0;
            while (v & 1u) { v >>= 1; ++c; }     // trailing one-bits of (i-1)
            for (int j = 0; j < d_; ++j)
                state_[static_cast<std::size_t>(j)] ^= V_[static_cast<std::size_t>(j)][static_cast<std::size_t>(c)];
        }
        constexpr double inv = 1.0 / 4294967296.0;  // 2^-32
        for (int j = 0; j < d_; ++j) {
            const std::uint32_t x = state_[static_cast<std::size_t>(j)] ^ shift_[static_cast<std::size_t>(j)];
            out[j] = static_cast<double>(x) * inv;
        }
        ++i_;
    }

    void reset() { i_ = 0; std::fill(state_.begin(), state_.end(), 0u); }

private:
    // Joe-Kuo initialization: dimension -> (s = poly degree, a = inner coeff
    // bits, m = odd initial direction integers). Dimension 1 is implicit.
    struct Init { int s; std::uint32_t a; std::array<std::uint32_t, 6> m; int mlen; };

    static const Init& init_for(int dim1based) {
        static const Init table[] = {
            {1, 0, {1, 0, 0, 0, 0, 0}, 1},          // dim 2
            {2, 1, {1, 3, 0, 0, 0, 0}, 2},          // dim 3
            {3, 1, {1, 3, 1, 0, 0, 0}, 3},          // dim 4
            {3, 2, {1, 1, 1, 0, 0, 0}, 3},          // dim 5
            {4, 1, {1, 1, 3, 3, 0, 0}, 4},          // dim 6
            {4, 4, {1, 3, 5, 13, 0, 0}, 4},         // dim 7
            {5, 2, {1, 1, 5, 5, 17, 0}, 5},         // dim 8
            {5, 4, {1, 1, 5, 5, 5, 0}, 5},          // dim 9
            {5, 7, {1, 1, 7, 11, 13, 0}, 5},        // dim 10
            {5, 11, {1, 1, 5, 1, 1, 0}, 5},         // dim 11
            {5, 13, {1, 3, 5, 5, 5, 0}, 5},         // dim 12
            {6, 1, {1, 1, 1, 11, 7, 9}, 6},         // dim 13
        };
        return table[dim1based - 2];
    }

    void build_directions() {
        V_.assign(static_cast<std::size_t>(d_), {});
        // Dimension 1: V[k] = 2^(31-k) (van der Corput / radical inverse base 2).
        for (int k = 0; k < kBits; ++k)
            V_[0][static_cast<std::size_t>(k)] = std::uint32_t{1} << (kBits - 1 - k);

        for (int j = 1; j < d_; ++j) {
            const Init& in = init_for(j + 1);
            const int s = in.s;
            auto& vj = V_[static_cast<std::size_t>(j)];
            const int upto = s < kBits ? s : kBits;
            for (int k = 0; k < upto; ++k)
                vj[static_cast<std::size_t>(k)] = in.m[static_cast<std::size_t>(k)] << (kBits - 1 - k);
            for (int k = s; k < kBits; ++k) {
                std::uint32_t val = vj[static_cast<std::size_t>(k - s)]
                                  ^ (vj[static_cast<std::size_t>(k - s)] >> s);
                for (int i = 1; i < s; ++i)
                    if ((in.a >> (s - 1 - i)) & 1u)
                        val ^= vj[static_cast<std::size_t>(k - i)];
                vj[static_cast<std::size_t>(k)] = val;
            }
        }
    }

    int d_;
    std::uint64_t i_ = 0;
    std::vector<std::array<std::uint32_t, kBits>> V_;
    std::vector<std::uint32_t> state_;
    std::vector<std::uint32_t> shift_;
};

} // namespace lob::bt
