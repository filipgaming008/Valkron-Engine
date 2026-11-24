#pragma once

#include "vlk/Core/Hash.hpp"

#include <cstdint>
#include <format>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace vlk {
namespace detail {

struct StringIdRegistry {
    static StringIdRegistry& get() {
        static StringIdRegistry r;
        return r;
    }

    std::mutex mutex;
    std::unordered_map<uint64_t, std::string> names;
};

inline void registerStringIdImpl(uint64_t hash, std::string_view name) {
    auto& r = StringIdRegistry::get();
    std::lock_guard lock(r.mutex);
    r.names.try_emplace(hash, name);
}

inline std::string nameForImpl(uint64_t hash) {
    auto& r = StringIdRegistry::get();
    std::lock_guard lock(r.mutex);
    if (auto it = r.names.find(hash); it != r.names.end())
        return it->second;
    return std::format("<{:016x}>", hash);
}

} // namespace detail

inline void detail::registerStringId(uint64_t hash, std::string_view name) {
    detail::registerStringIdImpl(hash, name);
}

inline std::string StringId::nameFor(uint64_t hash) {
    return detail::nameForImpl(hash);
}

} // namespace vlk
