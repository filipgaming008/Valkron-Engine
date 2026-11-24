#pragma once

#include "Scene/Component.hpp"

namespace Valkron {

    class VALKRON_API RenderableComponent : public Component {
        public:
            ~RenderableComponent() override = default;

            bool isVisible() const { return m_visible; }
            void setVisible(bool visible) { m_visible = visible; }

        protected:
            bool m_visible = true;
    };

}
