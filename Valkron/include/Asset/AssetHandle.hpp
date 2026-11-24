#pragma once

#include "Core/Core.hpp"

#include <memory>

namespace Valkron {

    template<typename T>
    class AssetHandle {
        public:
            AssetHandle() = default;
            explicit AssetHandle(std::shared_ptr<T> resource)
                : m_resource(std::move(resource)) {}

            bool valid() const { return m_resource != nullptr; }
            explicit operator bool() const { return valid(); }

            T* get() const { return m_resource.get(); }
            T& operator*() const { return *m_resource; }
            T* operator->() const { return m_resource.get(); }

            std::shared_ptr<T> shared() const { return m_resource; }
            void reset() { m_resource.reset(); }

        private:
            std::shared_ptr<T> m_resource;
    };

}
