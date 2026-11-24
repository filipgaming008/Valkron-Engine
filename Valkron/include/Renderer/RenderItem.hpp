#pragma once

#include "glm/glm.hpp"

namespace Valkron {

    class Material;
    class GpuMesh;

    struct RenderItem {
        Material* material = nullptr;
        GpuMesh* mesh = nullptr;
        glm::mat4 model{1.0f};
    };

}
