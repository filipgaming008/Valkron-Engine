#pragma once

#include "Core/Core.hpp"
#include "Renderer/RenderTarget.hpp"

#include "glm/glm.hpp"

namespace Valkron {

    struct VALKRON_API ClearFlags {
        bool color = true;
        bool depth = true;
    };

    class VALKRON_API RenderPass {
        public:
            RenderPass() = default;

            void setTarget(RenderTarget* target);
            void setClearColor(const glm::vec4& color);
            void setClearFlags(ClearFlags flags);

            RenderTarget* getTarget() const { return m_target; }
            const glm::vec4& getClearColor() const { return m_clearColor; }
            ClearFlags getClearFlags() const { return m_clearFlags; }

            void begin();
            void end();

        private:
            RenderTarget* m_target = nullptr;
            glm::vec4 m_clearColor{0.08f, 0.08f, 0.12f, 1.0f};
            ClearFlags m_clearFlags{true, true};
    };

}
