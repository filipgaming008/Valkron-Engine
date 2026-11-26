#pragma once

#include <cstdint>

namespace vlk {
namespace render {

// -- Named camera views (ED-8.1) ------------------------------------------------
//
// Each scene pass renders one of two named camera views (the manifest's
// "view": "game" | "editor"). Each view owns a slice range of the shared
// camera UBO (view-major: view * MAX_FRAMES_IN_FLIGHT + frame), per-pass
// camera descriptor sets pointing at those slices, and its own bound
// CameraNode (ResourceRegistry::setCamera / setEditorCamera). Kept in its
// own header so PassGraph and ResourceRegistry share it without including
// each other (the ARCH split: the pass graph meets the registry only
// through PassRuntimeLinks + these constants).

inline constexpr uint32_t kViewCount = 2;
/// setCamera() — the Game window's view (and the default pipeline's only
/// view, which the editor preview then renders).
inline constexpr uint32_t kGameView = 0;
/// setEditorCamera() — the editor preview's view when a scene pass declares
/// "view": "editor".
inline constexpr uint32_t kEditorView = 1;

} // namespace render
} // namespace vlk
