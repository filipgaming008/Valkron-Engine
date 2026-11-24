#pragma once

#include "Scene/Component.hpp"

namespace Valkron {

    class VALKRON_API ColliderComponent : public Component {
        public:
            ~ColliderComponent() override = default;

            virtual bool intersects(const ColliderComponent& other) const = 0;

            bool isTrigger() const { return m_isTrigger; }
            void setTrigger(bool value) { m_isTrigger = value; }

        protected:
            bool m_isTrigger = false;
    };

}
