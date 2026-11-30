// Regression test for the GCC loop-vectorizer miscompile of the LZ match
// copies (see the "-fno-tree-loop-vectorize" CMake comment).
//
// There is no legally obtainable open-source Kraken *compressor*: the only
// public decompressor (powzix/ooz, GPLv3 per its own file headers, which
// this project is itself derived from) can only "compress" by loading the
// proprietary oo2core_7_win64.dll from a licensed game install, which we
// are not allowed to use or ship here. Instead, this test hand-builds
// minimal, valid Kraken bitstreams using only the quantum-header formats
// documented (and implemented) in kraken.cpp itself:
//   - an "uncompressed quantum" sub-header, to seed the first 16 KiB of
//     output with arbitrary bytes, and
//   - a "whole match" quantum sub-header, which tells the decoder that an
//     entire 16 KiB quantum is byte-for-byte identical to the 16 KiB that
//     ends `distance` bytes earlier in the output.
//
// A whole-match quantum is decoded by Kraken_CopyWholeMatch(), which is
// exactly the function the vectorizer-fix commit calls out: it copies
// within the destination buffer from a short distance back, so each step
// must observe the bytes the *previous* step just wrote.
//
// Why distances 25..31: shorter distances (1..24) do not reproduce the
// miscompile with GCC 14 (checked with 14.2 and 14.4). Inspecting the generated code
// (Kraken_CopyWholeMatch, compiled standalone) shows GCC's own vectorizer
// inserts a runtime guard that falls back to scalar/byte copies whenever
// distance <= 24, and -mavx2 32-byte (YMM) vectorized copies are only used
// above that. A 32-byte vectorized load+store is only actually safe when
// distance >= 32 (otherwise the load reads bytes this same vector op is
// about to overwrite). That leaves exactly distance in [25, 31] as a gap
// where GCC's own guard is *not* conservative enough and the vectorized
// copy reads stale data -- confirmed empirically: with the base (pre-fix)
// CMakeLists flags, distances 25-31 reconstruct the periodic pattern
// wrongly, while distances <= 24 and >= 32 (and the whole 1..15 range)
// all decode correctly even without -fno-tree-loop-vectorize. Chaining
// whole-match quantums at one of these distances turns the output into a
// tight period-`distance` repeating stream, which is exactly the shape
// that triggers the bad vectorization.
//
// Every byte sequence here is fully deterministic (no RNG in the Kraken
// sense; the only randomness is a fixed-seed xorshift used purely to
// generate varied, reproducible *seed* content for the first quantum of
// some vectors), so expected output is computed independently of
// Kraken_Decompress and does not depend on any external tool.

#include "kraken.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr size_t kQuantumSize = 0x4000;   // LZNA-path quantum size (16 KiB)
constexpr size_t kBlockSize = 0x40000;    // decoder header repeats every 256 KiB

// Deterministic, seeded xorshift32 PRNG (only used to make varied seed
// bytes for the generator; never touches the compiled bitstream format).
uint32_t xorshift32(uint32_t &state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

void append_u8(std::vector<uint8_t> &out, uint8_t b) { out.push_back(b); }

// 2-byte Kraken block header: decoder_type=5 (LZNA path; is_kraken_decoder
// is false for it, so the per-quantum cap is 0x4000), no checksums, not a
// block-level "uncompressed" block, no restart.
void append_block_header(std::vector<uint8_t> &out) {
    append_u8(out, 0x0C);
    append_u8(out, 0x05);
}

// "Uncompressed" LZNA quantum sub-header (v == 2 branch of
// LZNA_ParseQuantumHeader): declares compressed_size == raw quantum size,
// which makes Kraken_DecodeStep do a plain memmove of the following bytes.
void append_uncompressed_quantum_header(std::vector<uint8_t> &out) {
    append_u8(out, 0xBF);
    append_u8(out, 0xFF);
}

// "Whole match" LZNA quantum sub-header (v == 0 branch): the quantum has
// compressed_size == 0 and is instead a verbatim copy of the previous
// `distance` bytes, extended across the full quantum length by
// Kraken_CopyWholeMatch. Only valid for 1 <= distance <= 0x8000.
void append_whole_match_quantum_header(std::vector<uint8_t> &out, uint32_t distance) {
    append_u8(out, 0x3F);
    append_u8(out, 0xFF);
    uint32_t v = 0x8000u + (distance - 1);
    append_u8(out, (uint8_t)(v >> 8));
    append_u8(out, (uint8_t)(v & 0xFF));
}

struct Vector {
    std::string name;
    std::vector<uint8_t> compressed;
    std::vector<uint8_t> expected;
};

// Builds a Kraken_Decompress-compatible stream that produces total_size
// bytes (a multiple of kQuantumSize, ideally of kBlockSize to exercise
// multiple block headers): the very first 16 KiB quantum is raw seed data
// from `seed`, and every following quantum is a whole-match quantum whose
// distance comes from dist_schedule[(q-1) % dist_schedule.size()].
Vector build_vector(const std::string &name, size_t total_size,
                     const std::vector<uint8_t> &seed,
                     const std::vector<uint32_t> &dist_schedule) {
    if (total_size % kQuantumSize != 0) {
        fprintf(stderr, "total_size must be a multiple of 0x4000\n");
        abort();
    }
    if (seed.size() != kQuantumSize) {
        fprintf(stderr, "seed must be exactly one quantum (0x4000 bytes)\n");
        abort();
    }

    size_t num_quantums = total_size / kQuantumSize;

    Vector v;
    v.name = name;
    v.expected.resize(total_size);
    std::memcpy(v.expected.data(), seed.data(), kQuantumSize);

    for (size_t q = 0; q < num_quantums; q++) {
        size_t dst_offset = q * kQuantumSize;
        if (dst_offset % kBlockSize == 0)
            append_block_header(v.compressed);

        if (q == 0) {
            append_uncompressed_quantum_header(v.compressed);
            v.compressed.insert(v.compressed.end(), seed.begin(), seed.end());
            continue;
        }

        uint32_t distance = dist_schedule[(q - 1) % dist_schedule.size()];
        if (distance == 0 || distance > dst_offset) {
            fprintf(stderr, "invalid distance %u at quantum %zu\n", distance, q);
            abort();
        }
        append_whole_match_quantum_header(v.compressed, distance);

        uint8_t *dst = v.expected.data() + dst_offset;
        const uint8_t *src = dst - distance;
        for (size_t i = 0; i < kQuantumSize; i++)
            dst[i] = src[i];
    }
    return v;
}

std::vector<uint8_t> incrementing_seed() {
    std::vector<uint8_t> seed(kQuantumSize);
    for (size_t i = 0; i < seed.size(); i++)
        seed[i] = (uint8_t)(i * 7 + 3);
    return seed;
}

std::vector<uint8_t> pseudo_random_seed(uint32_t rng_seed) {
    std::vector<uint8_t> seed(kQuantumSize);
    uint32_t state = rng_seed;
    for (size_t i = 0; i < seed.size(); i++)
        seed[i] = (uint8_t)(xorshift32(state) & 0xFF);
    return seed;
}

std::vector<uint32_t> range_schedule(uint32_t lo, uint32_t hi) {
    std::vector<uint32_t> v;
    for (uint32_t d = lo; d <= hi; d++)
        v.push_back(d);
    return v;
}

} // namespace

int main() {
    std::vector<Vector> vectors;

    // The vulnerable range: GCC's own vectorizer guard only falls back to
    // scalar for distance <= 24, but a 32-byte (AVX2 YMM) vectorized
    // load+store is only actually safe for distance >= 32. Cycling through
    // every distance 25..31 over a 1 MiB buffer exercises that gap on
    // every one of the vulnerable distances, repeated many times.
    vectors.push_back(build_vector(
        "offsets_25_31_vulnerable_1MiB", 1024 * 1024, incrementing_seed(),
        range_schedule(25, 31)));

    // Same vulnerable distances, but with a pseudo-random seed and a
    // bigger, multi-block 4 MiB buffer (16 block headers), to also stress
    // block boundaries and confirm the bug isn't an artifact of one
    // specific seed pattern.
    vectors.push_back(build_vector(
        "offsets_25_31_vulnerable_4MiB", 4u * 1024 * 1024, pseudo_random_seed(0xC0FFEEu),
        range_schedule(25, 31)));

    // Controls: distances GCC's guard handles correctly (<=24 falls back
    // to scalar; >=32 is wide enough that the vectorized copy can't read
    // not-yet-written bytes). These must pass on every build, buggy or
    // fixed -- they are a sanity check on the generator/harness, not on
    // the fix, and they also document the exact boundary of the bug.
    vectors.push_back(build_vector(
        "control_safe_offset_24_256KiB", 256 * 1024, incrementing_seed(), {24}));
    vectors.push_back(build_vector(
        "control_safe_offset_32_256KiB", 256 * 1024, incrementing_seed(), {32}));
    vectors.push_back(build_vector(
        "control_safe_large_offset_256KiB", 256 * 1024, incrementing_seed(), {4096}));

    int failures = 0;
    for (auto &v : vectors) {
        std::vector<uint8_t> actual(v.expected.size());
        int n = Kraken_Decompress(v.compressed.data(), v.compressed.size(),
                                   actual.data(), actual.size());
        if (n != (int)actual.size()) {
            printf("[FAIL] %s: Kraken_Decompress returned %d, expected %zu\n",
                   v.name.c_str(), n, actual.size());
            failures++;
            continue;
        }
        size_t first_mismatch = (size_t)-1;
        size_t mismatch_count = 0;
        for (size_t i = 0; i < actual.size(); i++) {
            if (actual[i] != v.expected[i]) {
                if (first_mismatch == (size_t)-1)
                    first_mismatch = i;
                mismatch_count++;
            }
        }
        if (mismatch_count != 0) {
            printf("[FAIL] %s: %zu/%zu bytes mismatched, first at offset %zu "
                   "(got 0x%02x, expected 0x%02x)\n",
                   v.name.c_str(), mismatch_count, actual.size(), first_mismatch,
                   actual[first_mismatch], v.expected[first_mismatch]);
            failures++;
        } else {
            printf("[PASS] %s: %zu bytes matched\n", v.name.c_str(), actual.size());
        }
    }

    if (failures != 0) {
        printf("%d of %zu vectors FAILED\n", failures, vectors.size());
        return 1;
    }
    printf("All %zu vectors passed\n", vectors.size());
    return 0;
}
