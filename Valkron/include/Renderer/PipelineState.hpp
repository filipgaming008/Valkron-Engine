#pragma once

#include "Core/Core.hpp"

#include <cstdint>

namespace Valkron {

    enum class BlendMode : uint8_t {
        None,
        Alpha,
        Additive,
        Multiply
    };

    enum class CullMode : uint8_t {
        None,
        Front,
        Back,
        FrontAndBack
    };

    enum class DepthFunc : uint8_t {
        Never,
        Less,
        Equal,
        LessEqual,
        Greater,
        NotEqual,
        GreaterEqual,
        Always
    };

    struct VALKRON_API PipelineState {
        bool depthTest = true;
        bool depthWrite = true;
        DepthFunc depthFunc = DepthFunc::Less;
        BlendMode blendMode = BlendMode::None;
        CullMode cullMode = CullMode::Back;

        bool operator==(const PipelineState& other) const {
            return depthTest == other.depthTest
                && depthWrite == other.depthWrite
                && depthFunc == other.depthFunc
                && blendMode == other.blendMode
                && cullMode == other.cullMode;
        }

        uint64_t hash() const {
            uint64_t h = 0;
            h |= static_cast<uint64_t>(depthTest) << 0;
            h |= static_cast<uint64_t>(depthWrite) << 1;
            h |= static_cast<uint64_t>(depthFunc) << 2;
            h |= static_cast<uint64_t>(blendMode) << 5;
            h |= static_cast<uint64_t>(cullMode) << 8;
            return h;
        }
    };

}
