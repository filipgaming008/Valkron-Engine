#include "Renderer/API/RendererAPI.hpp"
#include "Renderer/API/OpenGLRendererAPI.hpp"
#include "Core/Log.hpp"

namespace Valkron {

    RendererAPIType RendererAPI::s_api = RendererAPIType::OpenGL;

    std::unique_ptr<RendererAPI> RendererAPI::Create(RendererAPIType type) {
        switch (type) {
            case RendererAPIType::OpenGL:
                return std::make_unique<OpenGLRendererAPI>();
            case RendererAPIType::None:
                break;
        }
        VALKRON_CORE_ASSERT(false, "Unsupported RendererAPIType");
        return nullptr;
    }

}
