// SPDX-License-Identifier: GPL-2.0-or-later
#include "shell/sha256.hpp"
// The ARMv8 SHA-2 instructions: always where the compiler targets them (arm64 Apple devices), and on other arm64
// Linux and Android hosts when the kernel says the CPU has them.
#if defined(__ARM_FEATURE_SHA2)
#include <arm_neon.h>
#define ATLAN_SHA2_ALWAYS 1
#elif defined(__aarch64__) && defined(__linux__) && defined(__clang__)
#include <arm_neon.h>
#include <sys/auxv.h>
#define ATLAN_SHA2_WHEN_PRESENT 1
#endif

namespace atlan::shell {
namespace {
constexpr std::array<std::uint32_t, 64> k{
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
}

Sha256::Sha256() noexcept
    : state_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19} {}

#if defined(ATLAN_SHA2_ALWAYS) || defined(ATLAN_SHA2_WHEN_PRESENT)
namespace {
// Four rounds per step.
#if defined(ATLAN_SHA2_WHEN_PRESENT)
__attribute__((target("sha2")))
#endif
void sha2_block(std::array<std::uint32_t, 8>& state_, const std::uint8_t* p) noexcept {
    uint32x4_t abcd = vld1q_u32(state_.data()), efgh = vld1q_u32(state_.data() + 4);
    const uint32x4_t abcd_in = abcd, efgh_in = efgh;
    std::array<uint32x4_t, 4> w{vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p))), vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p + 16))),
                                vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p + 32))), vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p + 48)))};
    for (unsigned step = 0; step < 16; ++step) {
        const uint32x4_t added = vaddq_u32(w[step & 3], vld1q_u32(k.data() + 4 * step));
        const uint32x4_t before = abcd;
        abcd = vsha256hq_u32(abcd, efgh, added);
        efgh = vsha256h2q_u32(efgh, before, added);
        if (step < 12)  // the message schedule for the step four ahead
            w[step & 3] = vsha256su1q_u32(vsha256su0q_u32(w[step & 3], w[(step + 1) & 3]), w[(step + 2) & 3], w[(step + 3) & 3]);
    }
    vst1q_u32(state_.data(), vaddq_u32(abcd, abcd_in));
    vst1q_u32(state_.data() + 4, vaddq_u32(efgh, efgh_in));
}
}
#endif
#if !defined(ATLAN_SHA2_ALWAYS)
namespace {
constexpr std::uint32_t rotr(std::uint32_t x, unsigned n) noexcept { return (x >> n) | (x << (32 - n)); }
void scalar_block(std::array<std::uint32_t, 8>& state_, const std::uint8_t* p) noexcept {
    std::array<std::uint32_t, 64> w{};
    for (unsigned i = 0; i < 16; ++i)
        w[i] = std::uint32_t{p[4 * i]} << 24 | std::uint32_t{p[4 * i + 1]} << 16 | std::uint32_t{p[4 * i + 2]} << 8 | p[4 * i + 3];
    for (unsigned i = 16; i < 64; ++i) {
        const auto s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const auto s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    auto [a, b, c, d, e, f, g, h] = state_;
    for (unsigned i = 0; i < 64; ++i) {
        const auto t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
        const auto t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
    state_[4] += e; state_[5] += f; state_[6] += g; state_[7] += h;
}
}
#endif

void Sha256::block(const std::uint8_t* p) noexcept {
#if defined(ATLAN_SHA2_ALWAYS)
    sha2_block(state_, p);
#elif defined(ATLAN_SHA2_WHEN_PRESENT)
    static const bool present = (getauxval(AT_HWCAP) & (1UL << 6)) != 0;  // HWCAP_SHA2
    if (present) sha2_block(state_, p);
    else scalar_block(state_, p);
#else
    scalar_block(state_, p);
#endif
}

void Sha256::update(std::span<const std::byte> data) noexcept {
    length_ += data.size();
    const auto* p = reinterpret_cast<const std::uint8_t*>(data.data());
    std::size_t left = data.size();
    while (left != 0) {
        if (used_ == 0 && left >= buffer_.size()) {  // whole blocks straight from the input
            block(p);
            p += buffer_.size();
            left -= buffer_.size();
            continue;
        }
        buffer_[used_++] = *p++;
        --left;
        if (used_ == buffer_.size()) { block(buffer_.data()); used_ = 0; }
    }
}

std::string Sha256::hex() noexcept {
    const std::uint64_t bits = length_ * 8;
    buffer_[used_++] = 0x80;
    if (used_ > 56) {
        while (used_ < 64) buffer_[used_++] = 0;
        block(buffer_.data());
        used_ = 0;
    }
    while (used_ < 56) buffer_[used_++] = 0;
    for (unsigned i = 0; i < 8; ++i) buffer_[56 + i] = static_cast<std::uint8_t>(bits >> (56 - 8 * i));
    block(buffer_.data());
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (const auto word : state_)
        for (int shift = 28; shift >= 0; shift -= 4) out += digits[(word >> shift) & 15];
    return out;
}

std::string sha256_hex(std::span<const std::byte> data) {
    Sha256 hash;
    hash.update(data);
    return hash.hex();
}
}
