#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace ousia::core {

// SHA-256 over a byte stream. Used for content-addressed style/format dedup
// and for media asset identity (media_assets.sha256).
class Sha256 {
public:
    Sha256() { reset(); }

    void reset();
    void update(std::string_view bytes);
    void update(const void* data, std::size_t size);
    // Digest of everything hashed so far; the object stays usable afterwards.
    std::array<std::uint8_t, 32> digest() const;
    // Lower-case hex digest.
    std::string hexDigest() const;

    static std::string hex(std::string_view bytes);

private:
    void compress(const std::uint8_t* block);

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, 64> block_{};
    std::size_t blockSize_ = 0;
    std::uint64_t totalBytes_ = 0;
};

} // namespace ousia::core
