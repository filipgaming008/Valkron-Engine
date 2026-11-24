#pragma once

#include "Core/Core.hpp"
#include "Core/Log.hpp"
#include "Asset/AssetHandle.hpp"

#include <functional>
#include <memory>
#include <string>
#include <typeindex>
#include <unordered_map>

namespace Valkron {

    using AssetLoaderFn = std::function<std::shared_ptr<void>(const std::string&)>;

    class VALKRON_API AssetManager {
        public:
            using Id = std::string;

            AssetManager() = default;
            ~AssetManager() = default;

            AssetManager(const AssetManager&) = delete;
            AssetManager& operator=(const AssetManager&) = delete;

            static AssetManager& instance();

            template<typename T, typename Loader>
            void registerLoader(Loader&& loader) {
                std::type_index key = std::type_index(typeid(T));
                m_loaders[key] = [loader = std::forward<Loader>(loader)](const std::string& path) -> std::shared_ptr<void> {
                    auto resource = loader(path);
                    return std::static_pointer_cast<void>(resource);
                };
            }

            template<typename T>
            AssetHandle<T> load(const Id& id) {
                std::type_index key = std::type_index(typeid(T));

                auto cacheIt = m_cache.find(key);
                if (cacheIt != m_cache.end()) {
                    const auto& typedCache = cacheIt->second;
                    auto entryIt = typedCache.find(id);
                    if (entryIt != typedCache.end() && entryIt->second) {
                        return AssetHandle<T>(std::static_pointer_cast<T>(entryIt->second));
                    }
                }

                auto loaderIt = m_loaders.find(key);
                if (loaderIt == m_loaders.end() || !loaderIt->second) {
                    LOG_WARN("AssetManager: no loader registered for requested asset type");
                    return AssetHandle<T>();
                }

                std::shared_ptr<void> raw = loaderIt->second(id);
                if (!raw) {
                    LOG_ERROR("AssetManager: failed to load asset '" + id + "'");
                    return AssetHandle<T>();
                }

                m_cache[key][id] = raw;
                return AssetHandle<T>(std::static_pointer_cast<T>(raw));
            }

            template<typename T>
            AssetHandle<T> get(const Id& id) const {
                std::type_index key = std::type_index(typeid(T));
                auto cacheIt = m_cache.find(key);
                if (cacheIt == m_cache.end()) {
                    return AssetHandle<T>();
                }
                auto entryIt = cacheIt->second.find(id);
                if (entryIt == cacheIt->second.end() || !entryIt->second) {
                    return AssetHandle<T>();
                }
                return AssetHandle<T>(std::static_pointer_cast<T>(entryIt->second));
            }

            template<typename T>
            bool unload(const Id& id) {
                std::type_index key = std::type_index(typeid(T));
                auto cacheIt = m_cache.find(key);
                if (cacheIt == m_cache.end()) {
                    return false;
                }
                auto entryIt = cacheIt->second.find(id);
                if (entryIt == cacheIt->second.end()) {
                    return false;
                }
                cacheIt->second.erase(entryIt);
                return true;
            }

            bool unloadAll(const Id& id);

            template<typename T>
            void unloadType() {
                std::type_index key = std::type_index(typeid(T));
                m_cache.erase(key);
            }

            void clear();

            std::size_t size() const;

        private:
            std::unordered_map<std::type_index, AssetLoaderFn> m_loaders;
            std::unordered_map<std::type_index, std::unordered_map<Id, std::shared_ptr<void>>> m_cache;
    };

}
