#pragma once

/// Umbrella header for the Valkron engine public API.
/// Individual module headers can be included directly for faster builds.

// Core
#include "vlk/Core/Assert.hpp"
#include "vlk/Core/Defines.hpp"
#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Hash.hpp"
#include "vlk/Core/Log.hpp"

// Serialization
#include "vlk/Serialize/JsonSerializer.hpp"
#include "vlk/Serialize/Serialize.hpp"

// Events
#include "vlk/Event/EngineEvents.hpp"
#include "vlk/Event/EventBus.hpp"

// Nodes
#include "vlk/Node/Node.hpp"
#include "vlk/Node/NodeTypeRegistry.hpp"
#include "vlk/Node/Script.hpp"
#include "vlk/Node/TransformNode.hpp"

// Scenes
#include "vlk/Scene/SceneManager.hpp"

// Application
#include "vlk/Application/Application.hpp"
