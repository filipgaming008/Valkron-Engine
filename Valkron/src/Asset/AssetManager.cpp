#include "Asset/AssetManager.hpp"

namespace Valkron {

    AssetManager& AssetManager::instance() {
        static AssetManager s_instance;
        return s_instance;
    }

    bool AssetManager::unloadAll(const Id& id) {
        bool removed = false;
        for (auto& [type, typedCache] : m_cache) {
            auto it = typedCache.find(id);
            if (it != typedCache.end()) {
                typedCache.erase(it);
                removed = true;
            }
        }
        return removed;
    }

    void AssetManager::clear() {
        m_cache.clear();
    }

    std::size_t AssetManager::size() const {
        std::size_t total = 0;
        for (const auto& [type, typedCache] : m_cache) {
            total += typedCache.size();
        }
        return total;
    }

}