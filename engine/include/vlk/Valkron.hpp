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
#include "vlk/Node/Signal.hpp"
#include "vlk/Node/TransformNode.hpp"

// Scenes
#include "vlk/Scene/SceneManager.hpp"

// Physics
#include "vlk/Physics/PhysicsWorld.hpp"
#include "vlk/Physics/RigidBodyNode.hpp"

// Audio
#include "vlk/Audio/AudioDevice.hpp"
#include "vlk/Audio/AudioSourceNode.hpp"

// UI
#include "vlk/UI/Widget.hpp"

// Application
#include "vlk/Application/Application.hpp"
