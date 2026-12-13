#include "core/crypto/Sha256.h"

#include <algorithm>
#include <cstring>

namespace ousia::core {

namespace {

constexpr std::array<std::uint32_t, 64> kRoundConstants = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

inline std::uint32_t rotr(std::uint32_t value, unsigned bits)
{
    return (value >> bits) | (value << (32 - bits));
}

} // namespace

void Sha256::reset()
{
    state_ = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    blockSize_ = 0;
    totalBytes_ = 0;
}

void Sha256::compress(const std::uint8_t* block)
{
    std::array<std::uint32_t, 64> w{};
    for (int i = 0; i < 16; ++i) {
        w[static_cast<std::size_t>(i)] = (static_cast<std::uint32_t>(block[i * 4]) << 24)
            | (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16)
            | (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8)
            | static_cast<std::uint32_t>(block[i * 4 + 3]);
    }
    for (std::size_t i = 16; i < 64; ++i) {
        const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    std::uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
    std::uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
    for (std::size_t i = 0; i < 64; ++i) {
        const std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        const std::uint32_t ch = (e & f) ^ (~e & g);
        const std::uint32_t temp1 = h + s1 + ch + kRoundConstants[i] + w[i];
        const std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }
    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
}

void Sha256::update(const void* data, std::size_t size)
{
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    totalBytes_ += size;
    while (size > 0) {
        const std::size_t take = std::min(size, block_.size() - blockSize_);
        std::memcpy(block_.data() + blockSize_, bytes, take);
        blockSize_ += take;
        bytes += take;
        size -= take;
        if (blockSize_ == block_.size()) {
            compress(block_.data());
            blockSize_ = 0;
        }
    }
}

void Sha256::update(std::string_view bytes)
{
    update(bytes.data(), bytes.size());
}

std::array<std::uint8_t, 32> Sha256::digest() const
{
    Sha256 copy = *this;
    const std::uint64_t bitLength = copy.totalBytes_ * 8;
    const auto padding = static_cast<std::uint8_t>(0x80);
    copy.update(&padding, 1);
    const std::uint8_t zero = 0;
    while (copy.blockSize_ != 56) {
        copy.update(&zero, 1);
    }
    std::array<std::uint8_t, 8> lengthBytes{};
    for (int i = 0; i < 8; ++i) {
        lengthBytes[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(bitLength >> (56 - i * 8));
    }
    copy.update(lengthBytes.data(), lengthBytes.size());

    std::array<std::uint8_t, 32> out{};
    for (int i = 0; i < 8; ++i) {
        out[static_cast<std::size_t>(i * 4)] = static_cast<std::uint8_t>(copy.state_[static_cast<std::size_t>(i)] >> 24);
        out[static_cast<std::size_t>(i * 4 + 1)] = static_cast<std::uint8_t>(copy.state_[static_cast<std::size_t>(i)] >> 16);
        out[static_cast<std::size_t>(i * 4 + 2)] = static_cast<std::uint8_t>(copy.state_[static_cast<std::uint8_t>(i)] >> 8);
        out[static_cast<std::size_t>(i * 4 + 3)] = static_cast<std::uint8_t>(copy.state_[static_cast<std::size_t>(i)]);
    }
    return out;
}

std::string Sha256::hexDigest() const
{
    static const char* kHex = "0123456789abcdef";
    const auto raw = digest();
    std::string out;
    out.reserve(raw.size() * 2);
    for (const auto byte : raw) {
        out.push_back(kHex[byte >> 4]);
        out.push_back(kHex[byte & 0x0F]);
    }
    return out;
}

std::string Sha256::hex(std::string_view bytes)
{
    Sha256 hash;
    hash.update(bytes);
    return hash.hexDigest();
}

} // namespace ousia::core
