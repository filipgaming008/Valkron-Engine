#include "Application/Application.hpp"
#include "Engine/Engine.hpp"
#include "Asset/AssetManager.hpp"
#include "Asset/BuiltinLoaders.hpp"
#include "Core/Log.hpp"

namespace Valkron {

    void Engine::Init() {
        registerBuiltinAssetLoaders(AssetManager::instance());
        LOG_DEBUG("Valkron Engine Initialized!");
    }

}