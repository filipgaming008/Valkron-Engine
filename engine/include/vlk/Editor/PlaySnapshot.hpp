#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Serialize/Serialize.hpp"

#include <filesystem>
#include <memory>
#include <string>

namespace vlk {

class Node;

/// Pre-play snapshot of the edited scene (ED-2 play/stop semantics):
/// playing never permanently edits the scene — Stop destroys the live tree
/// and rebuilds it from this capture. ED-3 (scene tabs) reuses the struct
/// per tab; the field names/shape below are the reuse contract.
struct VLK_API PlaySnapshot {
    /// Source file of the scene at play time (empty when untitled); Stop
    /// re-points the scene manager's current path to it.
    std::filesystem::path scenePath;
    /// Registry type name of the scene root ("TransformNode", ...) — the
    /// restore creates a fresh root through NodeTypeRegistry.
    std::string rootType;
    /// Serialized scene root (full subtree: properties, scripts, children,
    /// recorded connections — exactly Node::vlkSerialize's document format).
    SerializeNode tree;
};

/// Serializes `sceneRoot` (the ACTIVE SCENE root — not the engine root, so
/// app-owned standalone nodes survive play sessions untouched) into a
/// snapshot. `scenePath` records the source file for Stop's path restore.
PlaySnapshot capturePlaySnapshot(Node& sceneRoot,
                                 const std::filesystem::path& scenePath = {});

/// Registry-creates the snapshot's root type and loads the serialized tree
/// into it (children/scripts are re-created via NodeTypeRegistry inside
/// Node::vlkSerialize; connections load as pending). The caller attaches the
/// returned tree and calls resolvePendingConnections(*root) once it hangs in
/// its final place. Null on failure (unknown root type / empty tree — reason
/// logged).
std::shared_ptr<Node> restorePlaySnapshot(const PlaySnapshot& snapshot);

} // namespace vlk
