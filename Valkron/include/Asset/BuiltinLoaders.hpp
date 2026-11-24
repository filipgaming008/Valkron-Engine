#pragma once

#include "Core/Core.hpp"

#include <string>

namespace Valkron {

    class AssetManager;

    VALKRON_API void registerBuiltinAssetLoaders(AssetManager& manager);

}
