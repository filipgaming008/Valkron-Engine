#pragma once

#include "vlk/Core/Defines.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace vlk {

/// Compile-time FNV-1a 64-bit hash.
inline constexpr uint64_t fnv1a64(std::string_view str, uint64_t seed = 0xcbf29ce484222325ULL) {
    uint64_t hash = seed;
    for (char c : str) {
        hash ^= static_cast<uint64_t>(static_cast<unsigned char>(c));
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

/// Interned identifier: a stable 64-bit hash of a string with a debug-mode
/// name registry so logs and tools can recover the original string.
class VLK_API StringId {
public:
    consteval StringId(std::string_view name)
        : hash_(fnv1a64(name)) {
        // Names are only registered in non-consteval contexts; consteval use
        // keeps the hash only.
    }

    constexpr explicit StringId(uint64_t hash) : hash_(hash) {}

    constexpr uint64_t hash() const { return hash_; }
    constexpr bool isValid() const { return hash_ != 0; }

    /// Recovers the original name, or "<hash>" if this id was constructed
    /// directly from a hash. Debug/tooling use only.
    static std::string nameFor(uint64_t hash);

    friend constexpr bool operator==(StringId a, StringId b) { return a.hash_ == b.hash_; }
    friend constexpr bool operator!=(StringId a, StringId b) { return a.hash_ != b.hash_; }
    friend constexpr bool operator<(StringId a, StringId b) { return a.hash_ < b.hash_; }

private:
    uint64_t hash_ = 0;
};

namespace detail {
/// Runtime registration point for consteval-constructed ids. Called lazily
/// from call sites that need the name back.
VLK_API void registerStringId(uint64_t hash, std::string_view name);
} // namespace detail

} // namespace vlk

namespace std {
template <>
struct hash<vlk::StringId> {
    size_t operator()(vlk::StringId id) const noexcept {
        return static_cast<size_t>(id.hash());
    }
};
} // namespace std

/// Constructs a StringId and registers its name for debug lookup.
#define VLK_STRING_ID(name)                                                        \
    ([] {                                                                          \
        constexpr ::vlk::StringId id(#name);                                       \
        ::vlk::detail::registerStringId(id.hash(), #name);                         \
        return id;                                                                 \
    }())
