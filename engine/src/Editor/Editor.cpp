#include "vlk/Editor/Editor.hpp"

#include "vlk/Core/Assert.hpp"
#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Editor/AssetBrowser.hpp"
#include "vlk/Editor/IconCache.hpp"
#include "vlk/Editor/PlaySnapshot.hpp"
#include "vlk/Editor/Project.hpp"
#include "vlk/Editor/ViewportPicking.hpp"
#include "vlk/Node/Node.hpp"
#include "vlk/Node/NodeTypeRegistry.hpp"
#include "vlk/Node/TransformNode.hpp"
#include "vlk/Physics/RigidBodyNode.hpp"
#include "vlk/Render/Camera.hpp"
#include "vlk/Render/MeshLoader.hpp"
#include "vlk/Render/MeshNode.hpp"
#include "vlk/Render/RenderPipeline.hpp"
#include "vlk/Render/Renderer.hpp"
#include "vlk/Scene/SceneManager.hpp"
#include "vlk/Serialize/JsonSerializer.hpp"
#include "vlk/Serialize/Serialize.hpp"
#include "vlk/Window/Window.hpp"

#include <imgui.h>
#include <imgui_internal.h>
#include <backends/imgui_impl_glfw.h>
#include <backends/imgui_impl_vulkan.h>

// Image header reads for the texture preview (dimensions only — the GPU
// upload goes through Renderer::getTextureView; the implementation TU is
// ResourceRegistry.cpp, this include is declarations-only).
#include <stb_image.h>

// ImGuizmo (compiled into the vlk_imgui static target). Relative include: the
// vendored source directory is not on the engine's include path.
#include "../../vendor/imguizmo/src/ImGuizmo.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cmath>
#include <cfloat>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace vlk {

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

namespace {

/// Result callback handed to ImGui's Vulkan backend; matches engine policy
/// (unexpected Vulkan failures are fatal).
void editorCheckVkResult(VkResult result) {
    if (result == VK_SUCCESS)
        return;
    VLK_PANIC("ImGui Vulkan backend error: VkResult {}", static_cast<int>(result));
}

/// Drag&drop payload type for Node* pointers exchanged between hierarchy rows.
constexpr const char* kNodePayloadType = "VLK_NODE_PTR";

/// Offscreen target the scene pass renders into (the sample app's render
/// pipeline manifest); displayed as the Viewport panel's camera preview.
constexpr const char* kSceneColorTarget = "scene_color";

/// ED-8: offscreen target of the GAME view (the second scene pass in the
/// sample manifest) — displayed by the popped-out Game window while a play
/// session runs.
constexpr const char* kGameColorTarget = "game_color";

/// ED-8.1: true when the active pipeline renders a separate EDITOR view (a
/// scene pass declaring "view": "editor") — the preview then shows that
/// view, and the game view gets its own camera binding. With the default
/// single-view pipeline the preview IS the game view.
bool pipelineHasEditorView(const Renderer& renderer) {
    for (const RenderPassDesc& desc : renderer.pipeline().passes()) {
        if (desc.kind == "scene" && desc.view == "editor")
            return true;
    }
    return false;
}

/// Letterboxes `aspect` inside `avail` (the ED-4 preview math, shared by the
/// Viewport preview and the ED-8 Game window).
ImVec2 letterboxSize(ImVec2 avail, float aspect) {
    ImVec2 size = avail;
    if (aspect > 0.0f && avail.x > 0.0f && avail.y > 0.0f) {
        if (avail.x / avail.y > aspect)
            size.x = avail.y * aspect;
        else
            size.y = avail.x / aspect;
    }
    return size;
}

/// ED-9: the icon-debug log's state names.
const char* iconStateName(IconCache::State state) {
    switch (state) {
        case IconCache::State::Ready:
            return "ready";
        case IconCache::State::Fallback:
            return "fallback";
        case IconCache::State::Missing:
            return "missing";
    }
    return "?";
}

/// Undo/redo history cap (entries).
constexpr size_t kHistoryLimit = 64;

/// Node types offered by the hierarchy's Add Child menu (sorted for a stable
/// menu order; the registry is fully populated before the first editor frame).
const std::vector<std::string>& sortedNodeTypeNames() {
    static const std::vector<std::string> names = [] {
        std::vector<std::string> result;
        for (const auto& [typeName, factory] : NodeTypeRegistry::get().nodeTypes())
            result.push_back(typeName);
        std::sort(result.begin(), result.end());
        return result;
    }();
    return names;
}

/// True when `target` is `root` itself or lives anywhere under it. Used to
/// validate pointers that may have been destroyed by a scene switch.
bool isNodeInTree(const Node* root, const Node* target) {
    if (root == nullptr || target == nullptr)
        return false;
    if (root == target)
        return true;
    for (const auto& child : root->children()) {
        if (isNodeInTree(child.get(), target))
            return true;
    }
    return false;
}

uint32_t countNodes(const Node* root) {
    if (root == nullptr)
        return 0;
    uint32_t count = 1;
    for (const auto& child : root->children())
        count += countNodes(child.get());
    return count;
}

/// The ImGui tab-bar label: SceneTab::title() minus the dirty suffix (the
/// tab bar draws its own unsaved dot via ImGuiTabItemFlags_UnsavedDocument,
/// and the label string must stay STABLE — ImGui identifies tab items by
/// their label hash).
std::string tabBarLabel(const SceneTab& tab) {
    std::string label = tab.title();
    static constexpr std::string_view dirtySuffix = " ●";
    if (tab.dirty && label.size() > dirtySuffix.size() &&
        label.compare(label.size() - dirtySuffix.size(), dirtySuffix.size(),
                      dirtySuffix) == 0)
        label.resize(label.size() - dirtySuffix.size());
    return label;
}

CameraNode* findCamera(Node* root) {
    if (root == nullptr)
        return nullptr;
    for (auto& child : root->children()) {
        if (auto* camera = dynamic_cast<CameraNode*>(child.get()))
            return camera;
        if (auto* found = findCamera(child.get()))
            return found;
    }
    return nullptr;
}

// -- Asset browser (ED-4) --------------------------------------------------------

/// Human-readable file size for the browser rows ("8 B", "1.2 KB", ...).
std::string formatSizeBytes(std::uintmax_t bytes) {
    char text[32] = "";
    if (bytes < 1024)
        std::snprintf(text, sizeof(text), "%llu B", static_cast<unsigned long long>(bytes));
    else if (bytes < 1024ull * 1024)
        std::snprintf(text, sizeof(text), "%.1f KB",
                      static_cast<double>(bytes) / 1024.0);
    else
        std::snprintf(text, sizeof(text), "%.1f MB",
                      static_cast<double>(bytes) / (1024.0 * 1024.0));
    return text;
}

/// ImGui InputText resize callback for std::string-backed buffers (the
/// imgui_demo.cpp pattern): the widget grows the script buffer through this
/// callback instead of a fixed-capacity char array.
int scriptBufferResizeCallback(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* buffer = static_cast<std::string*>(data->UserData);
        buffer->resize(static_cast<size_t>(data->BufTextLen));
        data->Buf = buffer->data();
    }
    return 0;
}

/// Unescapes "\\n" sequences in the browser debug hook's edit step (script
/// content is provided on the command line as a single token).
std::string unescapeNewlines(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\' && i + 1 < text.size() && text[i + 1] == 'n') {
            out.push_back('\n');
            ++i;
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

/// Whitespace-trimmed copy (Save Scene As / Save Project As share the
/// emptiness rule; the modal prefills make it a formality).
std::string trimmedCopy(std::string_view text) {
    std::string trimmed(text);
    trimmed.erase(trimmed.begin(), std::find_if(trimmed.begin(), trimmed.end(),
                                                [](unsigned char c) { return !std::isspace(c); }));
    trimmed.erase(std::find_if(trimmed.rbegin(), trimmed.rend(),
                               [](unsigned char c) { return !std::isspace(c); })
                      .base(),
                  trimmed.end());
    return trimmed;
}

// -- Viewport picking (ED-1) ----------------------------------------------------

/// A press that moves further than this between press and release is a drag
/// (gizmo/fly-camera gesture), not a pick. In pixels.
constexpr float kPickDragThresholdPx = 6.0f;

/// Fallback picking-ray length when no camera far plane is available.
constexpr float kPickRayLength = 1000.0f;

/// Depth-first search for the RigidBodyNode owning `bodyId` (physics raycast
/// hits report Jolt body ids, not nodes).
RigidBodyNode* findBodyNode(Node* root, PhysicsBodyId bodyId) {
    if (root == nullptr)
        return nullptr;
    for (const auto& child : root->children()) {
        if (auto* body = dynamic_cast<RigidBodyNode*>(child.get()); body != nullptr &&
                                                                     body->bodyId() == bodyId)
            return body;
        if (auto* found = findBodyNode(child.get(), bodyId))
            return found;
    }
    return nullptr;
}

/// One-shot node->body pose sync over `node`'s subtree (ED-6.2, play start):
/// every RigidBodyNode — dynamic AND static — copies its current transform
/// into its physics body. `count` receives the number of nodes visited (the
/// play log reports it; bodies skipped for invalidity are included — they
/// have nothing to sync).
void syncBodyPosesFromNodes(Node* node, uint32_t& count) {
    if (node == nullptr)
        return;
    if (auto* body = dynamic_cast<RigidBodyNode*>(node)) {
        body->syncBodyFromNode();
        ++count;
    }
    for (const auto& child : node->children())
        syncBodyPosesFromNodes(child.get(), count);
}

/// Closest CPU triangle hit so far (node + world-space position/distance).
struct MeshPickResult {
    Node* node = nullptr;
    glm::vec3 position{0.0f};
    float distance = 0.0f;
};

/// Walks `node`'s subtree depth-first and intersects `ray` with every
/// MeshNode's loaded mesh (Möller–Trumbore over the triangles, ray transformed
/// into the node's local space). Mesh data is cached by asset path — loaded on
/// the first pick, load failures cached as empty geometry. Keeps the closest
/// hit in `best` (compared in world space, so non-uniform scales are fine).
void pickMeshTriangles(Node* node, const PickRay& ray,
                       std::unordered_map<std::string, MeshData>& meshCache,
                       MeshPickResult& best) {
    if (node == nullptr)
        return;
    if (auto* meshNode = dynamic_cast<MeshNode*>(node); meshNode != nullptr &&
                                                        !meshNode->meshPath.empty()) {
        const auto [entry, inserted] = meshCache.try_emplace(meshNode->meshPath);
        if (inserted)
            entry->second = loadMesh(meshNode->meshPath);
        const MeshData& data = entry->second;
        if (!data.vertices.empty() && !data.indices.empty()) {
            const glm::mat4 world = meshNode->worldMatrix();
            const glm::mat4 inverse = glm::inverse(world);
            // Degenerate (zero/inf) scale has no usable inverse — skip.
            const float determinant = glm::determinant(glm::mat3(inverse));
            if (std::isfinite(determinant) && std::abs(determinant) > 1e-12f) {
                // Ray in local space: same parameterization as the world ray
                // (origin through the point map, direction through the linear
                // map), so the local hit point maps straight back to world.
                const PickRay localRay{
                    glm::vec3(inverse * glm::vec4(ray.origin, 1.0f)),
                    glm::mat3(inverse) * ray.direction};
                float nearestLocal = 0.0f;
                bool hit = false;
                for (size_t index = 0; index + 2 < data.indices.size(); index += 3) {
                    const glm::vec3 a = data.vertices[data.indices[index]].position;
                    const glm::vec3 b = data.vertices[data.indices[index + 1]].position;
                    const glm::vec3 c = data.vertices[data.indices[index + 2]].position;
                    float localDistance = 0.0f;
                    if (viewportRayTriangleHit(localRay, a, b, c, localDistance) &&
                        (!hit || localDistance < nearestLocal)) {
                        nearestLocal = localDistance;
                        hit = true;
                    }
                }
                if (hit) {
                    const glm::vec3 worldHit = glm::vec3(
                        world * glm::vec4(localRay.origin + localRay.direction * nearestLocal,
                                          1.0f));
                    const float distance = glm::length(worldHit - ray.origin);
                    if (best.node == nullptr || distance < best.distance)
                        best = {node, worldHit, distance};
                }
            }
        }
    }
    for (const auto& child : node->children())
        pickMeshTriangles(child.get(), ray, meshCache, best);
}

// -- Transform edit state (undo/redo) ------------------------------------------

/// Local-space transform snapshot of a TransformNode (position/rotation/
/// scale) — the unit the editor's history stores and restores.
struct TransformState {
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 scale{1.0f};
};

TransformState captureTransform(const TransformNode& node) {
    return {node.local.position, node.local.rotation, node.local.scale};
}

void applyTransformState(TransformNode& node, const TransformState& state) {
    node.setPosition(state.position);
    node.setRotation(state.rotation);
    node.setScale(state.scale);
}

bool sameTransform(const TransformState& a, const TransformState& b) {
    constexpr float epsilon = 1e-6f;
    const glm::bvec3 positionEqual = glm::epsilonEqual(a.position, b.position, epsilon);
    const glm::bvec3 scaleEqual = glm::epsilonEqual(a.scale, b.scale, epsilon);
    const bool rotationEqual = glm::epsilonEqual(a.rotation.x, b.rotation.x, epsilon) &&
                               glm::epsilonEqual(a.rotation.y, b.rotation.y, epsilon) &&
                               glm::epsilonEqual(a.rotation.z, b.rotation.z, epsilon) &&
                               glm::epsilonEqual(a.rotation.w, b.rotation.w, epsilon);
    return glm::all(positionEqual) && glm::all(scaleEqual) && rotationEqual;
}

/// Decomposes a column-major transform matrix into translation/rotation/
/// scale. False for degenerate (zero) scale columns — the rotation cannot be
/// recovered there and the caller leaves the node untouched.
bool decomposeTransform(const glm::mat4& matrix, TransformState& out) {
    out.position = glm::vec3(matrix[3]);
    const glm::vec3 column0(matrix[0]);
    const glm::vec3 column1(matrix[1]);
    const glm::vec3 column2(matrix[2]);
    out.scale = {glm::length(column0), glm::length(column1), glm::length(column2)};
    if (out.scale.x < 1e-6f || out.scale.y < 1e-6f || out.scale.z < 1e-6f)
        return false;
    // GLM mat4 columns are the scaled, rotated basis vectors; normalizing
    // them rebuilds the rotation (glm::mat3's vec3 constructor takes columns).
    const glm::mat3 rotation(column0 / out.scale.x, column1 / out.scale.y,
                             column2 / out.scale.z);
    out.rotation = glm::normalize(glm::quat_cast(rotation));
    return true;
}

/// The inspector only snapshots position/rotation/scale widgets (the
/// TransformNode keys); other numeric triples don't touch the transform.
bool isTransformKey(std::string_view label) {
    return label == "position" || label == "rotation" || label == "scale";
}

/// Every element of `node` (array) is a number.
bool isNumericArray(const SerializeNode& node) {
    if (!node.isArray())
        return false;
    for (const SerializeNode& element : node.asArray()) {
        if (!element.isNumber())
            return false;
    }
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// Editor::Impl
// ---------------------------------------------------------------------------

struct Editor::Impl {
    Window* window = nullptr;
    Renderer* renderer = nullptr;
    bool initialized = false;

    // -- Scene & selection -----------------------------------------------------
    Node* sceneRoot = nullptr; // engine root (hierarchy root)
    Node* selected = nullptr;

    // -- Simulation ------------------------------------------------------------
    /// Transport state (ED-2). The application loop steps physics + node
    /// updates only while this is Playing; rendering + editing always run.
    PlayState playState = PlayState::Stopped;
    /// stop() queues the restore here; applyPendingNodeDestruction() applies
    /// it at the frame boundary (the outgoing tree's GPU resources must
    /// outlive the frame being recorded).
    bool pendingStop = false;
    std::function<void()> quitCallback;

    // -- Editor camera (ED-6.5) -----------------------------------------------
    /// Standalone camera the editor owns for the times the SCENE has no
    /// CameraNode (or playback is on). Never attached to the scene tree (it
    /// must not be ticked/rendered/serialized by the scene), so it is not
    /// started either — only its transform and projection parameters matter
    /// for view()/projection().
    std::unique_ptr<CameraNode> editorCamera;
    /// Internal ED-6.5 state: true while the EDITOR camera is the bound
    /// (active) one — when the scene has no CameraNode and during play.
    /// Not a user toggle (the Fly camera checkbox is gone; fly input always
    /// moves the ACTIVE camera).
    bool useEditorCamera = false;
    /// The camera the fly gesture currently drives (the scene CameraNode or
    /// the editor camera). Re-acquired on change: the editor camera inherits
    /// the outgoing view's pose, and the gesture's yaw/pitch re-derives from
    /// the target's rotation.
    CameraNode* flyTarget = nullptr;
    float editorYaw = 0.0f;   // radians around +Y
    float editorPitch = 0.0f; // radians; positive looks up
    float flySpeed = 4.0f;    // m/s (Shift doubles it, wheel dollies)

    // -- Viewport preview ----------------------------------------------------------
    /// ImGui texture wrapping the scene target's color view (built via
    /// ImGui_ImplVulkan_AddTexture in this TU — the renderer never includes
    /// imgui headers). Re-wrapped when the renderer's pass runtime is rebuilt
    /// (generation counter) or the view pointer changes.
    struct ViewportPreview {
        VkDescriptorSet set = VK_NULL_HANDLE;
        void* imageView = nullptr;
        uint32_t generation = 0;
        uint32_t width = 0;  // target extent (aspect + gizmo projection)
        uint32_t height = 0;
    };
    ViewportPreview preview;
    /// The preview image rect within the viewport window, recorded every
    /// frame (gizmo SetRect + camera input hit-testing).
    ImVec2 imageMin{0.0f, 0.0f};
    ImVec2 imageSize{0.0f, 0.0f};
    bool imageHovered = false;

    // -- Game window (ED-8.2) ---------------------------------------------------
    /// ImGui texture wrapping the GAME view target's color view ("game_color")
    /// — same wrap/epoch-cache pattern as the viewport preview above.
    ViewportPreview game;
    /// The user closed the Game window mid-session (X / middle-click):
    /// stays closed until the next Play from Stopped.
    bool gameWindowHidden = false;
    /// Open/close edge tracking for the lifecycle logs.
    bool gameWindowWasOpen = false;
    /// First-open placement done (the window is positioned OUTSIDE the main
    /// window bounds once; afterwards ImGui remembers the user's move/resize).
    bool gameWindowPositioned = false;
    /// Fallback-path state (Wayland): the reason was logged once; the Viewport's
    /// dock node was split once to host the Game panel beside it.
    bool gameFallbackLogged = false;
    bool gameDockSplitDone = false;
    /// The camera the game view showed last frame (bindCameras) — the Game
    /// window caption + camlog hook read it.
    const CameraNode* gameWindowCamera = nullptr;

    // -- Deferred ImGui descriptor-set frees (ED-8 resize race) -------------------
    /// Re-wrapped descriptor sets (viewport preview / Game window / texture
    /// preview) are NOT freed immediately: with multi-viewport the ImGui draw
    /// data referencing them lives in the main command buffer AND in the
    /// secondary viewports' backend-managed command buffers (a swapchain-
    /// deep ring — unthrottled runs keep several in flight). Freeing a set
    /// whose memory the pool can hand out again while those still execute is
    /// a silent GPU fault (no validation output; caught by resizing during
    /// play). Freed 8 editor frames after replacement.
    struct PendingSetFree {
        VkDescriptorSet set = VK_NULL_HANDLE;
        uint64_t dueFrame = 0;
    };
    uint64_t editorFrame = 0;
    std::vector<PendingSetFree> pendingSetFrees;
    /// Queues a replaced descriptor set for free (8 frames out).
    void freeTextureSetSoon(VkDescriptorSet set) {
        if (set != VK_NULL_HANDLE)
            pendingSetFrees.push_back({set, editorFrame + 8});
    }
    /// Frees the sets whose deferral has elapsed (top of Editor::render).
    void applyPendingSetFrees() {
        for (size_t index = pendingSetFrees.size(); index-- > 0;) {
            if (pendingSetFrees[index].dueFrame > editorFrame)
                continue;
            ImGui_ImplVulkan_RemoveTexture(pendingSetFrees[index].set);
            pendingSetFrees.erase(pendingSetFrees.begin() + static_cast<long>(index));
        }
    }

    // -- Gizmos ---------------------------------------------------------------------
    ImGuizmo::OPERATION gizmoOperation = ImGuizmo::TRANSLATE;
    bool gizmoSnap = false;
    bool gizmoDragging = false; // an ImGuizmo drag is in progress (any frame with a delta)

    // -- Viewport picking (ED-1) -------------------------------------------------------
    /// Left-press gesture over the preview image: latched on press inside the
    /// image rect, resolved on release unless an ImGuizmo drag ran during the
    /// gesture (`pickSuppressByGizmo`) or the pointer moved past the drag
    /// threshold (a drag, not a click).
    bool pickPressActive = false;
    bool pickSuppressByGizmo = false;
    ImVec2 pickPressPos{0.0f, 0.0f};
    /// CPU-side mesh data for the triangle-picking fallback, keyed by asset
    /// path (loaded on the first pick; failures cached as empty geometry).
    std::unordered_map<std::string, MeshData> pickMeshCache;
    /// Editor frame counter (drives the VLK_EDITOR_PICK_DEBUG click hook).
    uint64_t pickDebugFrame = 0;
    bool pickDebugParsed = false;
    struct PickDebugClick {
        float u = 0.5f;     // normalized image coords (0..1, top-left origin)
        float v = 0.5f;
        bool shift = false; // holds Shift while clicking (keep-selection path)
        std::string node;   // "node:" mode: click the node's projected position
        bool drag = false;  // "drag:" mode: press near the node, move, release
        float du1 = 0.0f;   // press offset from the node's projected position
        float dv1 = 0.0f;
        float du2 = 0.0f;   // release offset (drag target)
        float dv2 = 0.0f;
        uint64_t startFrame = 0; // editor frame the click's press fires on
    };
    std::vector<PickDebugClick> pickDebugClicks;

    // -- Play/stop debug hook (ED-2 verification; inert without the env var) ---
    struct PlayDebugStep {
        enum class Kind { Wait, Play, Pause, Stop, Position, Fly, CamLog, Quit };
        Kind kind = Kind::Wait;
        uint64_t frames = 0; // Wait: frames to hold; Fly: hold duration; CamLog: log duration
        std::string node;    // Position: node name (recursive lookup)
    };
    uint64_t playDebugFrame = 0;
    bool playDebugParsed = false;
    size_t playDebugCursor = 0;
    uint64_t playDebugDueFrame = 0; // first editor frame the next step may run on
    /// Frames of synthetic fly input left (the flyw:N step; counts down each
    /// frame, the last one releases the held controls).
    int64_t flyInjectLeft = 0;
    /// Frames of per-frame camera-binding logs left (the camlog:N step; each
    /// bindCameras() call logs both view bindings and counts down).
    uint64_t camLogFrames = 0;
    std::vector<PlayDebugStep> playDebugSteps;

    // -- Undo/redo ------------------------------------------------------------------
    /// History entries; [0, cursor) are undoable, [cursor, end) are redoable.
    /// Transform entries store before/after local transforms; Delete entries
    /// store the serialized subtree + parent + child index so undo can
    /// re-create the node (redo re-queues the deferred delete).
    struct HistoryEntry {
        enum class Kind { Transform, Delete };
        Kind kind = Kind::Transform;
        Node* node = nullptr; // Transform: edited node; Delete: deleted node
        // Transform edit
        TransformState before{};
        TransformState after{};
        // Node deletion
        Node* parent = nullptr;
        size_t childIndex = 0;
        SerializeNode serialized;
    };

    /// Per-scene-tab undo stacks (ED-3), keyed by the tab's STABLE id (tab
    /// indices shift when other tabs close). A tab's stack is DROPPED when
    /// its tree is suspended (tab switch) or closed: entries hold raw node
    /// pointers, and the suspend/resume cycle rebuilds the tree from its
    /// serialized state — the same rule the play/stop restore applies.
    struct TabUndo {
        std::vector<HistoryEntry> history;
        size_t cursor = 0;
    };
    std::unordered_map<uint64_t, TabUndo> tabUndo;

    /// Per-scene-tab play sessions (ED-3): the pre-play snapshot play()
    /// captured on the ACTIVE tab, consumed by the stop restore. Only the
    /// active tab can hold a live session (switching tabs stops playback
    /// first), but the storage is keyed by tab id so the structure is ready
    /// for per-tab play state reuse. wasDirty restores the tab's unsaved
    /// dot after the stop (play-session edits themselves are discarded).
    struct PlaySession {
        PlaySnapshot snapshot;
        bool wasDirty = false;
    };
    std::unordered_map<uint64_t, PlaySession> playSessions;

    // -- Scene tabs (ED-3) --------------------------------------------------------
    /// Queued tab operations (tab-bar clicks / debug hook), applied at the
    /// frame boundary — a switch or close destroys trees, which must never
    /// happen mid-frame (GPU resources the command buffer references).
    struct TabOp {
        enum class Kind { Activate, Close };
        Kind kind = Kind::Activate;
        uint64_t tabId = 0; // stable tab id (indices shift on close)
    };
    std::vector<TabOp> pendingTabOps;
    /// Tab awaiting the unsaved-changes answer (stable id), -1 when none.
    /// The modal or the verification hook resolves it via resolveClosePrompt.
    int64_t closePromptTabId = -1;
    std::string closePromptTitle; // captured when the prompt opens

    // -- Tab debug hook (ED-3 verification; inert without the env var) -----------
    struct TabDebugStep {
        enum class Kind { Wait, Create, Open, Activate, Close, Answer, MarkDirty, Tabs, Tree, Position, ClickTab, Quit };
        Kind kind = Kind::Wait;
        uint64_t frames = 0; // Wait: frames to hold
        int64_t index = 0;   // Activate/Close: tab index; Answer: choice; ClickTab: combined index
        std::string text;    // Create: name / Open: path / Position: node / Answer: verb
    };
    uint64_t tabDebugFrame = 0;
    bool tabDebugParsed = false;
    /// True once a non-empty VLK_EDITOR_TAB_DEBUG parsed (click instrumentation
    /// + extra logging run only then).
    bool tabDebugArmed = false;
    /// ED-7: one-shot "top tab bar draws scene tabs only" evidence line,
    /// printed on the first armed frame the bar draws.
    bool topBarLogged = false;
    size_t tabDebugCursor = 0;
    uint64_t tabDebugDueFrame = 0; // first editor frame the next step may run on
    std::vector<TabDebugStep> tabDebugSteps;

    // -- Asset browser (ED-4) ----------------------------------------------------
    AssetBrowser browser;
    bool browserRooted = false;   // lazily pointed at Paths::base()/assets/
    char browserFilter[128] = ""; // filter text box state
    /// relPath of the last-clicked row (Enter opens it).
    std::string browserSelectedRow;
    bool showBrowser = true;
    /// Deferred SetWindowFocus("Assets") (ED-6.3): File > Open Project...
    /// raises + focuses the panel so the pre-filtered picker is actually
    /// VISIBLE even when the panel is docked away as a tab or collapsed.
    /// Applied in drawMainWindow's host-window scope (a focus change issued
    /// inside the menu popup stack can be discarded with it).
    bool pendingBrowserFocus = false;
    /// Verification hook state (VLK_EDITOR_BROWSER_DEBUG): a pending folder
    /// toggle (relPath — the row loop flips its stored open state) and a
    /// request to log the VISIBLE rows of the next listing pass.
    std::string pendingBrowserToggle;
    bool browserDumpVisible = false;

    // -- Icons (ED-9) -----------------------------------------------------------
    /// Hot-swappable editor icon set: the manifest
    /// (`app/assets/editor/icons.json`) + the wrapped icon textures, resolved
    /// per drawing slot through ensureIcon(). The manifest loads lazily on
    /// the first slot (Paths must be initialized — it is, before the editor
    /// renders); Help > Reload Icons re-reads it.
    IconCache icons;
    bool iconsManifestTried = false;
    /// Loads the icon manifest once (first use; a missing manifest retries
    /// through the Help > Reload Icons path).
    void ensureIconManifest() {
        if (iconsManifestTried)
            return;
        iconsManifestTried = true;
        icons.loadManifest(IconCache::defaultManifestPath());
    }

    // -- Script tabs (ED-4, ED-7) ---------------------------------------------------
    /// Script edit tabs live in the Editor, not the SceneManager: they hold
    /// a text buffer + a file path, never a scene tree, so selecting one
    /// does not touch the scene attachment/undo/play machinery. Since ED-7
    /// they are NOT top-level tabs: they render in the VIEWPORT window's
    /// inner tab group (after the Scene tab), with the editing surface drawn
    /// inside the selected script tab (activeScriptId).
    struct ScriptTab {
        std::filesystem::path path; // absolute source file
        std::string buffer;         // editable text (CallbackResize-backed)
        bool dirty = false;
        uint64_t id = 0;            // stable id (prompt + pending closes)
    };
    std::vector<ScriptTab> scriptTabs;
    /// The selected script tab; -1 while the Viewport's inner tab group
    /// selects the Scene tab (preview + picking + gizmos + fly).
    int64_t activeScriptId = -1;
    uint64_t nextScriptId = 1;
    /// Queued script closes (requested mid-tab-bar-iteration; applied at the
    /// frame boundary by applyPendingScriptOps).
    struct ScriptOp {
        enum class Kind { Close };
        Kind kind = Kind::Close;
        uint64_t id = 0;
    };
    std::vector<ScriptOp> pendingScriptOps;
    /// The shared unsaved-changes prompt's tab kind (scene or script).
    bool closePromptIsScript = false;
    /// The shared unsaved-changes prompt's SCOPE (ED-3/ED-4 modal reused by
    /// ED-5): Tab = one tab's close (per-tab answer), AllTabs = a project
    /// switch (the answer applies to EVERY open tab), Quit = app close.
    enum class ClosePromptMode { Tab, AllTabs, Quit };
    ClosePromptMode closePromptMode = ClosePromptMode::Tab;
    /// ED-7: the last LOGGED Viewport tab selection ("scene" or
    /// "script '<name>'") — the selection + scene-input-gate log in
    /// drawViewportPanel fires on changes only (no per-frame spam).
    std::string lastViewportTabLog;

    // -- Project (ED-5) ------------------------------------------------------------
    /// Live project session: name + recents (the OPEN SCENES live in the
    /// SceneManager's tabs — single source of truth). savedProject is the
    /// last saved/loaded shape, the baseline projectShapeDirty() compares
    /// captureProjectData() against. projectActive marks that a project
    /// exists this session (created/opened) — a plain session (no project
    /// file) is never project-dirty.
    ProjectData project;
    std::filesystem::path projectPath; // current .vproj (empty = never saved)
    bool projectActive = false;
    ProjectData savedProject;
    /// Quit armed behind the unsaved-changes prompt (File > Quit).
    bool pendingQuit = false;
    /// A project switch (New/Open) pending behind the tab closes; applied by
    /// applyPendingProjectOp at the frame boundary once every tab is gone.
    struct PendingProjectOp {
        enum class Kind { None, New, Open };
        Kind kind = Kind::None;
        std::filesystem::path path; // Open: the .vproj to read
    };
    PendingProjectOp pendingProject;
    char saveProjectAsPath[256] = "";

    /// Live session shape for Save Project + the dirty comparison: scene
    /// tabs in tab order as asset-relative (or absolute) path strings, the
    /// active tab's index among the PERSISTED tabs (untitled in-memory tabs
    /// are not saved — a project stores file-backed scenes only; an untitled
    /// ACTIVE tab falls back to index 0), and the name. Recents ride along
    /// from `project` (not part of the dirty comparison).
    ProjectData captureProjectData() const {
        ProjectData data = project;
        data.openScenes.clear();
        SceneManager& scenes = SceneManager::get();
        const int active = scenes.activeIndex();
        int persistedActive = 0;
        for (int index = 0; index < scenes.tabCount(); ++index) {
            const SceneTab* tab = scenes.tab(index);
            if (!tab || tab->path.empty())
                continue; // untitled in-memory scene: nothing to reference
            data.openScenes.push_back(Project::pathKey(tab->path));
            if (index == active)
                persistedActive = static_cast<int>(data.openScenes.size()) - 1;
        }
        data.activeScene = persistedActive;
        return data;
    }

    /// Project dirtiness (quit prompt + title asterisk): an ACTIVE project
    /// whose session shape differs from the last saved/loaded state.
    bool projectShapeDirty() const {
        if (!projectActive)
            return false;
        const ProjectData current = captureProjectData();
        return current.name != savedProject.name ||
               current.openScenes != savedProject.openScenes ||
               current.activeScene != savedProject.activeScene;
    }

    bool anySceneTabDirty() const {
        SceneManager& scenes = SceneManager::get();
        for (int index = 0; index < scenes.tabCount(); ++index) {
            if (const SceneTab* tab = scenes.tab(index); tab && tab->dirty)
                return true;
        }
        return false;
    }

    bool anyScriptTabDirty() const {
        for (const ScriptTab& tab : scriptTabs) {
            if (tab.dirty)
                return true;
        }
        return false;
    }

    /// The first dirty tab's display name (the unsaved prompt's subject).
    std::string firstUnsavedTitle() const {
        SceneManager& scenes = SceneManager::get();
        for (int index = 0; index < scenes.tabCount(); ++index) {
            if (const SceneTab* tab = scenes.tab(index); tab && tab->dirty)
                return tab->title();
        }
        for (const ScriptTab& tab : scriptTabs) {
            if (tab.dirty)
                return tab.path.filename().string();
        }
        return {};
    }

    // -- Project debug hook (ED-5 verification; inert without the env var) --------
    struct ProjectDebugStep {
        enum class Kind {
            Wait, NewProj, Save, SaveTo, Open, AddScene, Activate, Scenes, Answer, Quit
        };
        Kind kind = Kind::Wait;
        uint64_t frames = 0; // Wait: frames to hold
        int64_t index = 0;   // Activate: tab index; Answer: choice
        std::string text;    // SaveTo/Open: project path; AddScene: scene rel path
    };
    uint64_t projectDebugFrame = 0;
    bool projectDebugParsed = false;
    size_t projectDebugCursor = 0;
    uint64_t projectDebugDueFrame = 0; // first editor frame the next step may run on
    std::vector<ProjectDebugStep> projectDebugSteps;

    ScriptTab* activeScriptTab() {
        if (activeScriptId < 0)
            return nullptr;
        for (ScriptTab& tab : scriptTabs)
            if (static_cast<int64_t>(tab.id) == activeScriptId)
                return &tab;
        return nullptr;
    }

    // -- Texture preview popup (ED-4) ------------------------------------------------
    /// The double-clicked image asset, resolved through
    /// Renderer::getTextureView and wrapped into an ImGui descriptor set
    /// (cached per view + texture epoch — the same invalidation rule as the
    /// viewport preview).
    struct TexturePreview {
        std::string assetPath; // browser-relative path being previewed
        VkDescriptorSet set = VK_NULL_HANDLE;
        void* imageView = nullptr;
        uint32_t generation = 0;
        uint32_t pixelWidth = 0;  // image header (stbi_info) — caption + aspect
        uint32_t pixelHeight = 0;
        bool headerFailed = false;
    };
    TexturePreview texturePreview;
    /// Set by the browser panel / debug hook; drawTexturePreview() (host
    /// window scope) opens the popup — popups must be opened in the same
    /// scope that begins them (the "Save Scene As" pattern).
    std::string pendingTexturePreviewPath;

    // -- Mesh info popup (ED-4) -----------------------------------------------------
    struct MeshInfoPopup {
        std::string assetPath;
        size_t vertexCount = 0;
        size_t indexCount = 0;
        std::uintmax_t fileBytes = 0;
        bool parsed = false;
        bool failed = false;
    };
    MeshInfoPopup meshInfo;
    std::string pendingMeshInfoPath;

    // -- Browser debug hook (ED-4 verification; inert without the env var) --------
    struct BrowserDebugStep {
        enum class Kind { Wait, List, Filter, Refresh, Open, Scenes, Scripts, Edit, Save, Texture, ProjectPicker, Toggle, Rows, ScriptTab, CloseScript, Answer, IconInfo, IconsReload, Quit };
        Kind kind = Kind::Wait;
        uint64_t frames = 0; // Wait: frames to hold
        std::string text;    // Filter/Open/Edit/Texture/Toggle: argument
        int64_t index = 0;   // ScriptTab: viewport tab index (-1 = Scene tab)
    };
    uint64_t browserDebugFrame = 0;
    bool browserDebugParsed = false;
    size_t browserDebugCursor = 0;
    uint64_t browserDebugDueFrame = 0; // first editor frame the next step may run on
    std::vector<BrowserDebugStep> browserDebugSteps;

    /// In-flight transform edit: opened at drag start / widget activation,
    /// committed into history when the interaction ends. One at a time.
    bool editPending = false;
    Node* editPendingNode = nullptr;
    TransformState editPendingBefore{};

    // -- ImGui Vulkan backend ----------------------------------------------------
    /// Kept alive: PipelineInfoMain.RenderPass is rewritten and the main
    /// pipeline re-created when the renderer rebuilds its pass runtime (the
    /// pinned render pass is destroyed on a swapchain format change).
    ImGui_ImplVulkan_InitInfo vulkanInitInfo{};
    uint32_t pipelineGeneration = 0;

    // -- Panels ----------------------------------------------------------------
    bool showHierarchy = true;
    bool showInspector = true;
    bool showStats = true;
    uint32_t nodeCount = 0;

    // -- Inspector round-trip ---------------------------------------------------
    /// Snapshot of the selected node's serialized state (rebuilt every frame);
    /// widgets edit the tree and edits round-trip back onto the node.
    SerializeNode inspectorTree;
    bool editedThisFrame = false;    // any widget wrote back into the tree
    bool commitPhysicsNow = false;   // an edit was deactivated (drag released)
    bool physicsEditPending = false; // RigidBody edits awaiting a body restart
    bool inspectorDeactivated = false; // a transform widget drag ended this frame

    // -- Scene save-as modal --------------------------------------------------------
    char saveAsPath[256] = "";

    // -- Deferred hierarchy operations -------------------------------------------
    struct PendingOp {
        enum class Kind { Delete, Reparent };
        Kind kind = Kind::Delete;
        Node* node = nullptr;
        Node* target = nullptr; // reparent destination
    };
    std::vector<PendingOp> pendingOps;

    // -- Undo/redo (Editor.cpp) ------------------------------------------------------
    /// The ACTIVE tab's undo stack (created on demand); null while no tab
    /// is active (edits are dropped — nothing to attribute them to).
    TabUndo* activeUndo();
    /// Marks the ACTIVE tab unsaved (every edit path calls this).
    void markActiveTabDirty();
    void pushHistory(HistoryEntry&& entry);
    void beginTransformEdit(Node* node);
    void beginTransformEdit(Node* node, const TransformState& before);
    void commitTransformEdit();
    void undo();
    void redo();
    bool canUndo() const;
    bool canRedo() const;
    void recreateDeletedNode(HistoryEntry& entry);
    void reDeleteNode(HistoryEntry& entry);

    // -- Editor camera (Editor.cpp) ----------------------------------------------
    glm::quat editorCameraRotation() const;

    /// Aspect of the current preview target — the same value the renderer fed
    /// into the camera UBO for the frame the preview shows (image-rect
    /// fallback while no target exists).
    float previewAspect() const {
        if (preview.height > 0 && preview.width > 0)
            return static_cast<float>(preview.width) / static_cast<float>(preview.height);
        return imageSize.y > 0.0f ? imageSize.x / imageSize.y : 1.0f;
    }
};

// ---------------------------------------------------------------------------
// Editor::Impl — undo/redo (per scene tab, ED-3)
// ---------------------------------------------------------------------------

/// The active tab's undo stack, created on demand (the tab id keys it).
/// Null while no tab is active — edits without a tab are dropped.
Editor::Impl::TabUndo* Editor::Impl::activeUndo() {
    SceneManager& scenes = SceneManager::get();
    const SceneTab* tab = scenes.activeTab();
    if (!tab)
        return nullptr;
    return &tabUndo[tab->id];
}

/// Appends a committed entry at the cursor, discarding the redo tail and
/// trimming the oldest entries beyond the history cap.
void Editor::Impl::pushHistory(HistoryEntry&& entry) {
    TabUndo* undo = activeUndo();
    if (!undo)
        return;
    undo->history.resize(undo->cursor);
    undo->history.push_back(std::move(entry));
    if (undo->history.size() > kHistoryLimit) {
        const size_t excess = undo->history.size() - kHistoryLimit;
        undo->history.erase(undo->history.begin(),
                            undo->history.begin() + static_cast<long>(excess));
    }
    undo->cursor = undo->history.size();
    markActiveTabDirty();
}

bool Editor::Impl::canUndo() const {
    SceneManager& scenes = SceneManager::get();
    const SceneTab* tab = scenes.activeTab();
    if (!tab)
        return false;
    const auto it = tabUndo.find(tab->id);
    return it != tabUndo.end() && it->second.cursor > 0;
}

bool Editor::Impl::canRedo() const {
    SceneManager& scenes = SceneManager::get();
    const SceneTab* tab = scenes.activeTab();
    if (!tab)
        return false;
    const auto it = tabUndo.find(tab->id);
    return it != tabUndo.end() && it->second.cursor < it->second.history.size();
}

void Editor::Impl::markActiveTabDirty() {
    if (SceneTab* tab = SceneManager::get().activeTab())
        tab->dirty = true;
}

/// Opens an in-flight edit snapshot with the node's current transform.
/// A still-open edit on another node is committed first.
void Editor::Impl::beginTransformEdit(Node* node) {
    if (editPending && editPendingNode == node)
        return;
    commitTransformEdit();
    auto* transform = dynamic_cast<TransformNode*>(node);
    if (transform == nullptr || !isNodeInTree(sceneRoot, transform))
        return;
    editPending = true;
    editPendingNode = transform;
    editPendingBefore = captureTransform(*transform);
}

/// Opens an in-flight edit with an explicit before-state (used by the gizmo,
/// which must capture the pre-drag transform on the first manipulating frame).
void Editor::Impl::beginTransformEdit(Node* node, const TransformState& before) {
    if (editPending && editPendingNode == node)
        return;
    commitTransformEdit();
    auto* transform = dynamic_cast<TransformNode*>(node);
    if (transform == nullptr || !isNodeInTree(sceneRoot, transform))
        return;
    editPending = true;
    editPendingNode = transform;
    editPendingBefore = before;
}

/// Closes the in-flight edit: the node's current transform becomes the
/// entry's after-state. No-op edits (no visible change) are dropped.
void Editor::Impl::commitTransformEdit() {
    if (!editPending)
        return;
    Node* node = editPendingNode;
    editPending = false;
    editPendingNode = nullptr;

    auto* transform = dynamic_cast<TransformNode*>(node);
    if (transform == nullptr || !isNodeInTree(sceneRoot, transform))
        return;
    const TransformState after = captureTransform(*transform);
    if (sameTransform(editPendingBefore, after))
        return; // activated but never moved — no history entry

    HistoryEntry entry;
    entry.kind = HistoryEntry::Kind::Transform;
    entry.node = transform;
    entry.before = editPendingBefore;
    entry.after = after;
    pushHistory(std::move(entry));
}

void Editor::Impl::undo() {
    TabUndo* undo = activeUndo();
    if (!undo)
        return;
    commitTransformEdit(); // an interrupted drag/widget edit is kept first
    if (undo->cursor == 0)
        return;
    HistoryEntry& entry = undo->history[undo->cursor - 1];
    if (entry.kind == HistoryEntry::Kind::Transform) {
        auto* transform = dynamic_cast<TransformNode*>(entry.node);
        if (transform != nullptr && isNodeInTree(sceneRoot, transform)) {
            applyTransformState(*transform, entry.before);
            selected = transform;
        }
    } else {
        recreateDeletedNode(entry);
    }
    --undo->cursor;
    markActiveTabDirty();
}

void Editor::Impl::redo() {
    TabUndo* undo = activeUndo();
    if (!undo)
        return;
    commitTransformEdit();
    if (undo->cursor >= undo->history.size())
        return;
    HistoryEntry& entry = undo->history[undo->cursor];
    if (entry.kind == HistoryEntry::Kind::Transform) {
        auto* transform = dynamic_cast<TransformNode*>(entry.node);
        if (transform != nullptr && isNodeInTree(sceneRoot, transform)) {
            applyTransformState(*transform, entry.after);
            selected = transform;
        }
    } else {
        reDeleteNode(entry);
    }
    ++undo->cursor;
    markActiveTabDirty();
}

/// Undo of a deletion: rebuilds the node from the serialized subtree via the
/// node-type registry and re-attaches it to the recorded parent. Note: Node's
/// public hierarchy API appends children, so a node that was not the last
/// child comes back at the end of its parent's child list.
void Editor::Impl::recreateDeletedNode(HistoryEntry& entry) {
    const SerializeNode* typeNode = entry.serialized.find("type");
    if (typeNode == nullptr || entry.parent == nullptr ||
        !isNodeInTree(sceneRoot, entry.parent))
        return;
    std::shared_ptr<Node> recreated = NodeTypeRegistry::get().createNode(typeNode->asStringSafe());
    if (!recreated) {
        VLK_LOG_WARN("Editor: undo of delete failed: unknown node type '{}'",
                     typeNode->asStringSafe());
        return;
    }
    Serializer loader(entry.serialized, false);
    recreated->vlkSerialize(loader);
    entry.parent->addChild(std::move(recreated));
    entry.node = entry.parent->children().back().get();
    selected = entry.node;
    VLK_LOG_INFO("Editor: undo re-created '{}' under '{}'", entry.node->name(),
                 entry.parent->name());
}

/// Redo of a deletion: refreshes the captured subtree (the node may have been
/// edited between undo and redo) and queues the destruction through the
/// editor's deferred-delete path (never destroyed mid-frame).
void Editor::Impl::reDeleteNode(HistoryEntry& entry) {
    Node* node = entry.node;
    if (node == nullptr || !isNodeInTree(sceneRoot, node) || node->parent() == nullptr)
        return;
    Node* parent = node->parent();
    entry.parent = parent;
    entry.childIndex = 0;
    for (size_t index = 0; index < parent->children().size(); ++index) {
        if (parent->children()[index].get() == node) {
            entry.childIndex = index;
            break;
        }
    }
    SerializeNode tree;
    tree.makeObject();
    {
        Serializer saver(tree, true);
        node->vlkSerialize(saver);
    }
    entry.serialized = std::move(tree);
    selected = nullptr;
    pendingOps.push_back({PendingOp::Kind::Delete, node, nullptr});
}

// -- Editor camera -----------------------------------------------------------------

/// FPS-convention rotation of the fly camera: yaw around world +Y applied
/// after pitch around the camera's local +X.
glm::quat Editor::Impl::editorCameraRotation() const {
    return glm::angleAxis(editorYaw, glm::vec3(0.0f, 1.0f, 0.0f)) *
           glm::angleAxis(editorPitch, glm::vec3(1.0f, 0.0f, 0.0f));
}

// ---------------------------------------------------------------------------
// Editor — lifecycle
// ---------------------------------------------------------------------------

Editor::Editor()
    : impl_(std::make_unique<Impl>()) {}

Editor::~Editor() {
    shutdown(); // safety net; Application::run shuts down explicitly first
}

bool Editor::init(Window& window, Renderer& renderer) {
    Impl& impl = *impl_;
    if (impl.initialized) {
        VLK_LOG_WARN("Editor::init called on an already initialized editor");
        return true;
    }
    impl.window = &window;
    impl.renderer = &renderer;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    // ED-8.2: multi-viewport — ImGui windows positioned outside the main
    // window's bounds materialize as real OS windows (the Game window pops
    // out on Play). The vendored 1.93.1 GLFW backend registers the platform
    // hooks + VkSurface factory automatically for Vulkan clients (X11;
    // Wayland is excluded by the backend itself), and the Vulkan backend
    // creates + owns per-viewport swapchains/render passes from the
    // handshake below (PipelineInfoForViewports left default).
    io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
    ImGui::StyleColorsDark();

    Renderer::ImGuiBackendInfo backend;
    if (!renderer.getImGuiBackendInfo(backend)) {
        VLK_LOG_ERROR("Editor: renderer did not provide an ImGui backend handshake");
        ImGui::DestroyContext();
        impl.window = nullptr;
        impl.renderer = nullptr;
        return false;
    }

    // Zero-cleared (backend requirement), then filled from the renderer's
    // opaque handshake. No Vulkan types leak into this module's public API.
    ImGui_ImplVulkan_InitInfo& initInfo = impl.vulkanInitInfo;
    initInfo = {};
    initInfo.ApiVersion = backend.apiVersion;
    initInfo.Instance = static_cast<VkInstance>(backend.instance);
    initInfo.PhysicalDevice = static_cast<VkPhysicalDevice>(backend.physicalDevice);
    initInfo.Device = static_cast<VkDevice>(backend.device);
    initInfo.QueueFamily = *static_cast<const uint32_t*>(backend.queueFamily);
    initInfo.Queue = static_cast<VkQueue>(backend.queue);
    initInfo.DescriptorPoolSize = 64; // backend creates its own pool (fonts + textures)
    initInfo.MinImageCount = backend.minImageCount;
    initInfo.ImageCount = backend.imageCount;
    initInfo.PipelineInfoMain.RenderPass = static_cast<VkRenderPass>(backend.renderPass);
    initInfo.PipelineInfoMain.Subpass = 0;
    initInfo.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    initInfo.CheckVkResultFn = editorCheckVkResult;
    impl.pipelineGeneration = backend.runtimeGeneration;

    if (!ImGui_ImplGlfw_InitForVulkan(window.native(), /*install_callbacks=*/true)) {
        VLK_LOG_ERROR("Editor: ImGui GLFW backend initialization failed");
        ImGui::DestroyContext();
        impl.window = nullptr;
        impl.renderer = nullptr;
        return false;
    }
    if (!ImGui_ImplVulkan_Init(&initInfo)) {
        VLK_LOG_ERROR("Editor: ImGui Vulkan backend initialization failed");
        ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();
        impl.window = nullptr;
        impl.renderer = nullptr;
        return false;
    }

    impl.initialized = true;
    VLK_LOG_INFO("Editor initialized (ImGui {} — dockspace, hierarchy, inspector)",
                 ImGui::GetVersion());
    return true;
}

void Editor::shutdown() {
    Impl& impl = *impl_;

    // Drop scene pointers first: nodes may already be gone by the time the
    // application tears the editor down.
    impl.selected = nullptr;
    impl.sceneRoot = nullptr;
    impl.pendingOps.clear();
    impl.pendingStop = false;
    impl.playState = PlayState::Stopped;
    impl.playSessions.clear();
    impl.tabUndo.clear();
    impl.pendingTabOps.clear();
    impl.closePromptTabId = -1;
    impl.closePromptTitle.clear();
    impl.playDebugSteps.clear();
    impl.playDebugCursor = 0;
    impl.camLogFrames = 0;
    impl.gameWindowHidden = false;
    impl.gameWindowWasOpen = false;
    impl.gameWindowPositioned = false;
    impl.gameFallbackLogged = false;
    impl.gameDockSplitDone = false;
    impl.gameWindowCamera = nullptr;
    impl.pendingSetFrees.clear();
    impl.editorFrame = 0;
    impl.tabDebugSteps.clear();
    impl.tabDebugCursor = 0;
    // ED-4: script tabs + browser + preview popups hold no GPU state of
    // their own (the descriptor sets below do).
    impl.scriptTabs.clear();
    impl.activeScriptId = -1;
    impl.pendingScriptOps.clear();
    impl.closePromptIsScript = false;
    // ED-5: project session state is strings only (no GPU/scene pointers);
    // the pending switch/quit + hook state are dropped with everything else.
    impl.pendingProject = {};
    impl.pendingQuit = false;
    impl.closePromptMode = Impl::ClosePromptMode::Tab;
    impl.projectDebugSteps.clear();
    impl.projectDebugCursor = 0;
    impl.pendingTexturePreviewPath.clear();
    impl.pendingMeshInfoPath.clear();
    impl.browserDebugSteps.clear();
    impl.browserDebugCursor = 0;
    impl.editPending = false;
    impl.editPendingNode = nullptr;
    impl.gizmoDragging = false;
    impl.flyTarget = nullptr;
    impl.editorCamera.reset();

    if (!impl.initialized)
        return;

    // GPU quiescence FIRST: the last submitted frames' command buffers still
    // reference the preview + texture-preview descriptor sets freed below —
    // freeing them while a frame is in flight is a validation error
    // (VUID-vkFreeDescriptorSets-pDescriptorSets-00309).
    if (impl.renderer)
        impl.renderer->waitIdle();

    // The deferred re-wrap frees (ED-8) are idle-safe now: drain them, then
    // the cached sets (viewport preview + Game window + texture preview) go
    // back to ImGui's own pool before the backend tears them down.
    for (const auto& pending : impl.pendingSetFrees)
        ImGui_ImplVulkan_RemoveTexture(pending.set);
    impl.pendingSetFrees.clear();
    if (impl.preview.set != VK_NULL_HANDLE) {
        ImGui_ImplVulkan_RemoveTexture(impl.preview.set);
        impl.preview = {};
    }
    if (impl.game.set != VK_NULL_HANDLE) {
        ImGui_ImplVulkan_RemoveTexture(impl.game.set);
        impl.game = {};
    }
    if (impl.texturePreview.set != VK_NULL_HANDLE) {
        ImGui_ImplVulkan_RemoveTexture(impl.texturePreview.set);
        impl.texturePreview = {};
    }
    // ED-9: the icon cache's wrapped sets (plus any queued while a reload
    // ran) go back to ImGui's pool under the same quiesce.
    impl.icons.freeAllNow();

    // The last submitted frames may still reference ImGui's GPU objects
    // (per-frame vertex/index buffers, pipeline, descriptor sets): go through
    // the device idle before the backend tears them down.
    if (impl.renderer)
        impl.renderer->waitIdle();

    // Reverse init order: Vulkan backend (frees device objects while the
    // renderer is still alive), then GLFW backend, then the context.
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();

    impl.initialized = false;
    impl.window = nullptr;
    impl.renderer = nullptr;
    VLK_LOG_INFO("Editor shut down");
}

// ---------------------------------------------------------------------------
// Editor — state accessors
// ---------------------------------------------------------------------------

void Editor::setScene(Node* sceneRoot) {
    // Any in-flight transform edit is committed before the tree reference
    // changes (its node may belong to the outgoing scene).
    impl_->gizmoDragging = false;
    impl_->commitTransformEdit();
    impl_->sceneRoot = sceneRoot;
    if (impl_->selected && !isNodeInTree(sceneRoot, impl_->selected))
        impl_->selected = nullptr;
}

Node* Editor::selectedNode() const { return impl_->selected; }

void Editor::selectNode(Node* node) { impl_->selected = node; }

// -- Project session (ED-5) ----------------------------------------------------

const ProjectData& Editor::projectData() const { return impl_->project; }

const std::filesystem::path& Editor::projectPath() const { return impl_->projectPath; }

bool Editor::isProjectDirty() const { return impl_->projectShapeDirty(); }

bool Editor::wantsKeyboard() const {
    return impl_->initialized && ImGui::GetIO().WantCaptureKeyboard;
}

bool Editor::wantsMouse() const {
    return impl_->initialized && ImGui::GetIO().WantCaptureMouse;
}

PlayState Editor::playState() const { return impl_->playState; }

void Editor::play() {
    Impl& impl = *impl_;
    if (impl.playState == PlayState::Playing)
        return; // Play while playing: no-op
    if (impl.playState == PlayState::Paused) {
        // Resume: the application's accumulator reset means the simulation
        // continues from the frozen state at a fresh fixed step. ED-6.2: the
        // one-shot body sync runs here too, so edits made during the run —
        // including gizmo drags while paused — drive the live simulation.
        if (Node* scene = SceneManager::get().currentScene()) {
            uint32_t syncedBodies = 0;
            syncBodyPosesFromNodes(scene, syncedBodies);
            if (syncedBodies > 0)
                VLK_LOG_INFO("Editor: play resumed — synced {} rigid body pose(s) from "
                             "the edited node transforms",
                             syncedBodies);
        }
        impl.playState = PlayState::Playing;
        VLK_LOG_INFO("Editor: play resumed");
        return;
    }

    // Stopped -> Playing: capture the active scene (its state RIGHT NOW —
    // including unsaved edits — is what Stop will restore). Editing stays
    // allowed for the whole session; everything it touches is discarded by
    // the restore, so the undo history is reset (its node pointers die with
    // the rebuilt tree).
    SceneTab* tab = SceneManager::get().activeTab();
    Node* scene = SceneManager::get().currentScene();
    if (scene == nullptr || tab == nullptr || impl.sceneRoot == nullptr) {
        VLK_LOG_WARN("Editor: play ignored — no scene loaded");
        return;
    }
    impl.commitTransformEdit();
    impl.tabUndo.erase(tab->id);
    Impl::PlaySession session;
    session.snapshot = capturePlaySnapshot(*scene, SceneManager::get().currentScenePath());
    session.wasDirty = tab->dirty;
    const std::string rootType = session.snapshot.rootType;
    impl.playSessions[tab->id] = std::move(session);

    // ED-6.2: bodies are created at scene LOAD (RigidBodyNode::onStart) from
    // the then-current transforms; edits made while stopped move the NODE but
    // never the BODY, so the first play would simulate from the stale
    // load-time pose (the "correct only on the second run" report). One-shot
    // node->body sync over the whole tree — statics included, a moved floor
    // collider is stale the same way.
    uint32_t syncedBodies = 0;
    syncBodyPosesFromNodes(scene, syncedBodies);
    if (syncedBodies > 0)
        VLK_LOG_INFO("Editor: play — synced {} rigid body pose(s) from the edited node "
                     "transforms",
                     syncedBodies);

    impl.playState = PlayState::Playing;
    // ED-8.2: a NEW session reopens the Game window (a mid-session manual
    // close does not stick across sessions; position/docking are remembered).
    impl.gameWindowHidden = false;
    VLK_LOG_INFO("Editor: play started — scene tab {} ('{}') captured into the pre-play "
                 "snapshot (root type '{}')",
                 SceneManager::get().activeIndex(), scene->name(), rootType);
}

void Editor::pause() {
    Impl& impl = *impl_;
    if (impl.playState != PlayState::Playing)
        return; // Pause outside a play session: no-op
    impl.playState = PlayState::Paused;
    VLK_LOG_INFO("Editor: pause — simulation frozen (rendering + editing continue)");
}

void Editor::stop() {
    Impl& impl = *impl_;
    if (impl.playState == PlayState::Stopped)
        return; // Stop while stopped: no-op
    // The restore destroys the live tree — applied at the frame boundary
    // (see applyPendingNodeDestruction), like the deferred deletes.
    impl.pendingStop = true;
}

bool Editor::useEditorCamera() const { return impl_->useEditorCamera; }

void Editor::setQuitCallback(std::function<void()> callback) {
    impl_->quitCallback = std::move(callback);
}

// ---------------------------------------------------------------------------
// Editor — scene tabs (ED-3)
// ---------------------------------------------------------------------------

void Editor::activateTab(int index) {
    Impl& impl = *impl_;
    SceneTab* tab = SceneManager::get().tab(index);
    if (!tab || index == SceneManager::get().activeIndex())
        return;
    // Switching tabs while playing stops playback FIRST (the stop restore
    // is applied before the switch at the frame boundary — see
    // applyPendingTabOps).
    if (impl.playState != PlayState::Stopped)
        stop();
    queueActivateTab(index);
}

void Editor::requestCloseTab(int index) {
    Impl& impl = *impl_;
    SceneTab* tab = SceneManager::get().tab(index);
    if (!tab)
        return;

    // Unsaved changes: prompt instead of closing (Save / Don't Save /
    // Cancel). Headless (no editor UI) there is no prompt — close directly.
    if (tab->dirty && impl.initialized) {
        impl.closePromptTabId = static_cast<int64_t>(tab->id);
        impl.closePromptMode = Impl::ClosePromptMode::Tab;
        impl.closePromptTitle = tab->title();
        // Host-window scope: the modal is begun in drawMainWindow (the same
        // pattern as "Save Scene As").
        ImGui::OpenPopup("Unsaved Changes");
        VLK_LOG_INFO("Editor: close requested for unsaved scene tab {} ('{}') — "
                     "prompting",
                     index, impl.closePromptTitle);
        return;
    }
    if (index == SceneManager::get().activeIndex() && impl.playState != PlayState::Stopped)
        stop(); // closing the playing tab: stop first (same rule as switching)
    queueCloseTab(index);
}

void Editor::queueActivateTab(int index) {
    Impl& impl = *impl_;
    if (const SceneTab* tab = SceneManager::get().tab(index))
        impl.pendingTabOps.push_back({Impl::TabOp::Kind::Activate, tab->id});
}

void Editor::queueCloseTab(int index) {
    Impl& impl = *impl_;
    if (const SceneTab* tab = SceneManager::get().tab(index))
        impl.pendingTabOps.push_back({Impl::TabOp::Kind::Close, tab->id});
}

/// Queued tab operations, applied at the frame boundary (never mid-frame —
/// a switch/close destroys trees whose GPU resources the open command
/// buffer references). Runs AFTER the stop restore so "switch while
/// playing" restores the playing tab's state before suspending it.
void Editor::applyPendingTabOps() {
    Impl& impl = *impl_;
    if (impl.pendingTabOps.empty())
        return;
    SceneManager& scenes = SceneManager::get();

    for (const Impl::TabOp& op : impl.pendingTabOps) {
        const int index = scenes.indexOfTabId(op.tabId);
        if (index < 0)
            continue; // the tab closed/went away meanwhile
        if (op.kind == Impl::TabOp::Kind::Activate) {
            const int current = scenes.activeIndex();
            if (index == current)
                continue;
            // The outgoing tab's tree is suspended (destroyed and later
            // rebuilt from its serialized state): its undo stack holds raw
            // node pointers into it and is dropped, like the selection.
            impl.gizmoDragging = false;
            impl.commitTransformEdit();
            impl.selected = nullptr;
            impl.pendingOps.clear();
            if (const SceneTab* outgoing = scenes.tab(current))
                impl.tabUndo.erase(outgoing->id);
            scenes.activateScene(index);
        } else { // Close
            const bool closingActive = index == scenes.activeIndex();
            if (closingActive) {
                impl.gizmoDragging = false;
                impl.commitTransformEdit();
                impl.selected = nullptr;
                impl.pendingOps.clear();
            }
            impl.tabUndo.erase(op.tabId);
            impl.playSessions.erase(op.tabId);
            if (impl.closePromptTabId == static_cast<int64_t>(op.tabId))
                impl.closePromptTabId = -1;
            scenes.closeScene(index);
        }
    }
    impl.pendingTabOps.clear();
}

// ---------------------------------------------------------------------------
// Editor — deferred hierarchy operations
// ---------------------------------------------------------------------------

void Editor::applyPendingNodeDestruction() {
    Impl& impl = *impl_;
    // A queued Stop (ED-2) restores the pre-play snapshot here: the frame
    // that recorded GPU references to the outgoing tree is fully submitted
    // by now — the same reason the deletes below wait for this boundary.
    if (impl.pendingStop)
        applyStopRestore();
    // Queued tab switches/closes (ED-3) follow the stop restore: switching
    // tabs while playing stops FIRST (the restore above ran), then the
    // switch suspends the restored tab.
    applyPendingTabOps();
    // Script tab closes (ED-4): string state only (no GPU resources), but
    // applied at the same boundary — the top tab bar is mid-iteration when
    // the close is requested.
    applyPendingScriptOps();
    // A pending project switch (ED-5) performs its New/Open here, after the
    // closes above drained every tab — same boundary, same GPU-lifetime
    // rules as the tab ops (the switch attaches a fresh tree).
    applyPendingProjectOp();
    if (impl.pendingOps.empty()) {
        rebindDanglingCamera();
        return;
    }

    for (const Impl::PendingOp& op : impl.pendingOps) {
        switch (op.kind) {
            case Impl::PendingOp::Kind::Delete: {
                // The node may have gone away through another operation or a
                // scene switch since the menu click.
                if (!isNodeInTree(impl.sceneRoot, op.node))
                    continue;
                if (impl.selected == op.node)
                    impl.selected = nullptr;

                // Undo history: capture the subtree (serialized), parent and
                // child position before the destruction cascade runs, so
                // undo can re-create the node under the same parent.
                Impl::HistoryEntry entry;
                entry.kind = Impl::HistoryEntry::Kind::Delete;
                entry.node = op.node;
                entry.parent = op.node->parent();
                if (entry.parent != nullptr) {
                    for (size_t index = 0; index < entry.parent->children().size(); ++index) {
                        if (entry.parent->children()[index].get() == op.node) {
                            entry.childIndex = index;
                            break;
                        }
                    }
                }
                SerializeNode tree;
                tree.makeObject();
                {
                    Serializer saver(tree, true);
                    op.node->vlkSerialize(saver);
                }
                entry.serialized = std::move(tree);
                impl.pushHistory(std::move(entry));

                VLK_LOG_INFO("Editor: deleted node '{}'", op.node->name());
                op.node->destroyTree();
                impl.markActiveTabDirty();
                break;
            }
            case Impl::PendingOp::Kind::Reparent: {
                if (!isNodeInTree(impl.sceneRoot, op.node) ||
                    !isNodeInTree(impl.sceneRoot, op.target))
                    continue;
                if (op.node == op.target || !op.node->parent() ||
                    op.target->isDescendantOf(op.node))
                    continue;
                // detachFromParent() destroys the subtree (body/material
                // teardown) and returns the node alive; addChild() restarts
                // it under the new parent.
                if (std::shared_ptr<Node> detached = op.node->detachFromParent()) {
                    op.target->addChild(std::move(detached));
                    VLK_LOG_INFO("Editor: reparented '{}' under '{}'", op.node->name(),
                                 op.target->name());
                    impl.markActiveTabDirty();
                }
                break;
            }
        }
    }
    impl.pendingOps.clear();
    rebindDanglingCamera();
}

/// Re-binds the renderer's cameras when a view points at a node that died
/// with a tab switch/close, a stop restore or a scene change: the renderer
/// keeps raw camera pointers and DEREFERENCES them in beginFrame (camera UBO
/// upload), which runs before the app's next per-frame re-bind. ED-8.1: BOTH
/// views are checked (a dead scene camera can dangle in either — the game
/// view binds it during play while the editor view holds the editor camera).
void Editor::rebindDanglingCamera() {
    Impl& impl = *impl_;
    if (!impl.renderer || !impl.sceneRoot)
        return;
    // Any live camera works as the repair target (the next frame's
    // bindCameras applies the fine-grained routing): the scene tree's
    // camera, else the editor-owned one.
    CameraNode* camera = findCamera(impl.sceneRoot);
    if (camera == nullptr) {
        if (impl.editorCamera == nullptr)
            impl.editorCamera = std::make_unique<CameraNode>("editor-camera");
        camera = impl.editorCamera.get();
    }
    for (const std::string_view view : {"game", "editor"}) {
        const CameraNode* bound = nullptr;
        if (!impl.renderer->viewCamera(view, bound) || bound == nullptr ||
            bound == impl.editorCamera.get())
            continue; // nothing bound, or the editor camera (never dangles)
        if (isNodeInTree(impl.sceneRoot, bound))
            continue;
        impl.renderer->setCamera(camera);
        impl.renderer->setEditorCamera(camera);
        VLK_LOG_WARN("Editor: dangling camera re-bound to '{}' (scene tree lost the old one)",
                     camera->name());
        break; // both views were bound to the same node (or the fix covers it)
    }
}

/// The Stop half of ED-2: destroys the live (possibly play-edited) scene
/// tree and rebuilds it from the pre-play snapshot — registry-create root by
/// the stored type, load the serialized tree, re-attach under the engine
/// root, resolve pending connections. Everything the play session touched
/// (inspector edits, deletes, reparents) is discarded with the old tree.
/// ED-3: the snapshot is the ACTIVE tab's per-tab session (play/stop is
/// scoped to one tab; switching tabs stops playback first).
void Editor::applyStopRestore() {
    Impl& impl = *impl_;
    impl.pendingStop = false;
    if (impl.playState == PlayState::Stopped)
        return;

    // Editor state referencing the dying tree goes first: undo entries and
    // pending ops hold raw node pointers, and the restore creates NEW nodes
    // (the same staleness a scene switch causes, plus the freed tree).
    impl.gizmoDragging = false;
    impl.commitTransformEdit();
    impl.selected = nullptr;
    impl.pendingOps.clear();

    SceneManager& scenes = SceneManager::get();
    SceneTab* tab = scenes.activeTab();
    if (tab)
        impl.tabUndo.erase(tab->id); // node pointers die with the rebuilt tree

    // Consume THIS tab's play session (kept per tab id — see Impl).
    Impl::PlaySession session;
    if (tab) {
        if (const auto it = impl.playSessions.find(tab->id); it != impl.playSessions.end()) {
            session = std::move(it->second);
            impl.playSessions.erase(it);
        }
    }
    impl.playState = PlayState::Stopped;

    if (session.snapshot.tree.isNull()) {
        VLK_LOG_ERROR("Editor: stop without a pre-play snapshot — the live tree is kept");
        return;
    }

    std::shared_ptr<Node> restored = restorePlaySnapshot(session.snapshot);
    if (!restored) {
        VLK_LOG_ERROR("Editor: stop could not rebuild the pre-play scene; "
                      "the live tree is kept");
        return;
    }
    // SceneManager owns the active tab's root: destroy + detach the old
    // tree, attach/start the restored one, resolve its pending connections.
    if (!scenes.adoptScene(restored, session.snapshot.scenePath)) {
        VLK_LOG_ERROR("Editor: stop could not attach the restored scene '{}'",
                      restored->name());
        return;
    }
    // The pre-play unsaved state is restored with the tree (play-session
    // edits were discarded, so the dirty flag returns to the play-time one).
    // Re-fetch the tab: adoptScene may have grown the tab vector.
    if (SceneTab* restoredTab = scenes.activeTab())
        restoredTab->dirty = session.wasDirty;
    VLK_LOG_INFO("Editor: stop — scene tab {} ('{}') restored to the pre-play snapshot",
                 scenes.activeIndex(), restored->name());
}

// ---------------------------------------------------------------------------
// Editor — per-frame render
// ---------------------------------------------------------------------------

void Editor::render(CommandBuffer* cmd) {
    Impl& impl = *impl_;
    if (!impl.initialized || cmd == nullptr || cmd->native() == nullptr)
        return;

    ++impl.editorFrame;
    // ED-8: descriptor sets replaced by re-wraps are freed here (deferred
    // past the ImGui draw data that still referenced them — see
    // freeTextureSetSoon).
    impl.applyPendingSetFrees();
    // ED-9: the icon cache's own deferred-free queue (same 8-frame rule).
    impl.icons.nextFrame();

    // A scene switch or deferred delete may have destroyed the selection.
    if (impl.selected && !isNodeInTree(impl.sceneRoot, impl.selected))
        impl.selected = nullptr;

    // An in-flight transform edit (gizmo drag / inspector widget) that lost
    // its node or selection is committed before anything else references it.
    if (impl.editPending && (!isNodeInTree(impl.sceneRoot, impl.editPendingNode) ||
                             impl.editPendingNode != impl.selected)) {
        impl.gizmoDragging = false;
        impl.commitTransformEdit();
    }

    // The renderer bumped its pass-runtime generation: the render pass the
    // ImGui pipeline was built against was recreated (swapchain format
    // change) — rebuild the main pipeline against the current one.
    Renderer::ImGuiBackendInfo backend;
    if (impl.renderer->getImGuiBackendInfo(backend) &&
        backend.runtimeGeneration != impl.pipelineGeneration) {
        impl.pipelineGeneration = backend.runtimeGeneration;
        impl.vulkanInitInfo.PipelineInfoMain.RenderPass =
            static_cast<VkRenderPass>(backend.renderPass);
        ImGui_ImplVulkan_CreateMainPipeline(&impl.vulkanInitInfo.PipelineInfoMain);
        VLK_LOG_INFO("Editor: ImGui pipeline rebuilt for the recreated pass runtime");
    }

    impl.nodeCount = countNodes(impl.sceneRoot);

    // ED-2 verification hook (inert without VLK_EDITOR_PLAY_DEBUG): runs the
    // scripted transport before the panels draw, so state changes land the
    // same frame.
    updatePlayDebugHook();

    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplGlfw_NewFrame();

    ImGui::NewFrame();

    // ImGuizmo per-frame bookkeeping (draw-list setup); Manipulate calls run
    // inside the Viewport panel below.
    ImGuizmo::SetImGuiContext(ImGui::GetCurrentContext());
    ImGuizmo::BeginFrame();

    // Undo/redo shortcuts — skipped while a text field owns the keyboard
    // (the app window has focus whenever the editor is on screen).
    if (!ImGui::GetIO().WantTextInput) {
        if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Z))
            impl.undo();
        if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Y) ||
            ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z))
            impl.redo();
    }

    // ED-4: Ctrl+S saves the ACTIVE SCRIPT TAB (scenes save through File ->
    // Save Scene). Deliberately OUTSIDE the WantTextInput gate above — the
    // user is usually typing in the script buffer when saving, and ImGui has
    // no Ctrl+S binding of its own, so the chord reaches this check.
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S)) {
        for (size_t index = 0; index < impl.scriptTabs.size(); ++index) {
            if (static_cast<int64_t>(impl.scriptTabs[index].id) == impl.activeScriptId) {
                saveScriptTab(index);
                break;
            }
        }
    }

    drawMainWindow();
    drawHierarchyPanel();
    drawInspectorPanel();
    drawViewportPanel();
    drawStatsPanel();
    drawBrowserPanel(); // ED-4: bottom-left asset browser
    drawGameWindow();   // ED-8.2: popped-out Game window while a session runs

    ImGui::Render();

    // Hand the frame's draw data to the renderer: endFrame() records it into
    // the final swapchain pass, after every pipeline pass has run.
    impl.renderer->renderImGui(ImGui::GetDrawData());

    // ED-8.2: secondary viewports (the popped-out Game window) render through
    // the backends' platform/renderer hooks — the Vulkan backend acquires,
    // records, submits and presents each secondary viewport's OWN swapchain
    // here (fully backend-managed; the renderer's swapchain/present path for
    // the MAIN window is untouched). Both submissions hit the same graphics
    // queue and execute in submission order: a Game window frame samples the
    // previous frame's game_color (one frame of latency, standard pattern).
    if ((ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) != 0) {
        ImGui::UpdatePlatformWindows();
        ImGui::RenderPlatformWindowsDefault();
    }
}

// ---------------------------------------------------------------------------
// Panels — host window (menubar + play controls + dockspace)
// ---------------------------------------------------------------------------

void Editor::drawMainWindow() {
    Impl& impl = *impl_;
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    constexpr ImGuiWindowFlags hostFlags =
        ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;
    ImGui::Begin("Valkron Editor", nullptr, hostFlags);
    ImGui::PopStyleVar(3);

    // ED-3 verification hook (inert without VLK_EDITOR_TAB_DEBUG): scripted
    // tab create/open/activate/close/dirty. Runs inside the host window's
    // scope — the close step opens the unsaved-changes popup, which must
    // match the modal's scope below.
    updateTabDebugHook();

    // ED-4 verification hook (inert without VLK_EDITOR_BROWSER_DEBUG):
    // browser listing/filter + double-click equivalents + script editing/
    // saving. Same scope rules as the tab hook (the texture preview / mesh
    // info popups it requests are opened below, in this window's scope).
    updateBrowserDebugHook();

    // ED-7 note: the ED-4 Script Editor <-> Viewport focus handoff is GONE —
    // script editing now happens INSIDE the Viewport window (its inner tab
    // group), so there is no second window to raise and no focus to fight
    // over; the inner tab bar's own selection is the whole story.

    // ED-5 verification hook (inert without VLK_EDITOR_PROJECT_DEBUG):
    // scripted project new/open/save + scene adds/activations + session
    // logging. Same scope rules as the tab hook (the unsaved-changes popup
    // it may resolve is begun below, in this window's scope).
    updateProjectDebugHook();

    Node* scene = SceneManager::get().currentScene();
    const std::filesystem::path scenePath = SceneManager::get().currentScenePath();
    bool openSaveAs = false;
    bool openSaveProjectAs = false;

    if (ImGui::BeginMenuBar()) {
        if (ImGui::BeginMenu("File")) {
            if (ImGui::MenuItem("New Scene"))
                requestNewScene();
            ImGui::Separator();
            const bool canSave = !scenePath.empty() && scene != nullptr;
            if (ImGui::MenuItem("Save Scene", nullptr, /*selected=*/false, canSave))
                saveCurrentScene();
            if (ImGui::MenuItem("Save Scene As...", nullptr, /*selected=*/false,
                                scene != nullptr))
                openSaveAs = true;
            ImGui::Separator();
            // -- Project (ED-5) --------------------------------------------------
            if (ImGui::MenuItem("New Project"))
                requestNewProject();
            if (ImGui::MenuItem("Open Project..."))
                openProjectPicker(); // ED-6.3: raise + focus + filter (shared method)
            if (ImGui::BeginMenu("Open Recent Project")) {
                if (impl.project.recentProjects.empty()) {
                    ImGui::MenuItem("(none)", nullptr, /*selected=*/false,
                                    /*enabled=*/false);
                } else {
                    for (const std::string& entry : impl.project.recentProjects) {
                        if (ImGui::MenuItem(entry.c_str()))
                            requestOpenProject(Project::resolveKey(entry));
                    }
                }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Save Project", nullptr, /*selected=*/false,
                                /*enabled=*/impl.projectActive))
                saveProject();
            if (ImGui::MenuItem("Save Project As..."))
                openSaveProjectAs = true;
            ImGui::Separator();
            if (ImGui::MenuItem("Quit", "Alt+F4"))
                requestQuit();
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Edit")) {
            if (ImGui::MenuItem("Undo", "Ctrl+Z", false, impl.canUndo()))
                impl.undo();
            if (ImGui::MenuItem("Redo", "Ctrl+Y", false, impl.canRedo()))
                impl.redo();
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("View")) {
            ImGui::MenuItem("Hierarchy", nullptr, &impl.showHierarchy);
            ImGui::MenuItem("Assets", nullptr, &impl.showBrowser);
            ImGui::MenuItem("Inspector", nullptr, &impl.showInspector);
            ImGui::MenuItem("Stats", nullptr, &impl.showStats);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Help")) {
            // ED-9: the hot-swap action — re-reads the icon manifest +
            // re-resolves every icon texture from disk (overwrite a PNG
            // file, then this).
            if (ImGui::MenuItem("Reload Icons"))
                reloadIcons();
            ImGui::Separator();
            if (ImGui::MenuItem("About Valkron"))
                ImGui::OpenPopup("About Valkron");
            ImGui::EndMenu();
        }
        // ED-5: the project title, right-aligned in the menu bar row (the
        // host window is chromeless — this row IS the editor's title bar).
        drawProjectTitle();
        ImGui::EndMenuBar();
    }

    // Scene tabs (ED-3): one tab per open scene at the top of the host
    // window (above the dockspace). Click activates (queued to the frame
    // boundary), X / middle-click closes (dirty tabs prompt first).
    drawSceneTabBar();

    // ED-6.3: a deferred "raise the Assets panel" from File > Open Project...
    // (openProjectPicker) — applied OUTSIDE the menu popup stack, where the
    // focus change sticks (focusing a tab-docked window selects its tab).
    if (impl.pendingBrowserFocus) {
        impl.pendingBrowserFocus = false;
        ImGui::SetWindowFocus("Assets");
    }

    // "Save Scene As..." is opened here — in the host window's scope, outside
    // the menu bar/menu popup scopes (an OpenPopup issued inside the menu or
    // the menu bar dies with that popup stack and never reaches
    // BeginPopupModal below).
    if (openSaveAs) {
        // Prefill with the current scene's file name (asset-relative default
        // otherwise); the modal resolves it via Paths::assetPath.
        const std::string prefill = scenePath.empty() ? std::string("scenes/untitled.scene")
                                                      : scenePath.filename().string();
        std::snprintf(impl.saveAsPath, sizeof(impl.saveAsPath), "%s", prefill.c_str());
        ImGui::OpenPopup("Save Scene As");
    }

    if (ImGui::BeginPopupModal("About Valkron", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("%s v%s", VLK_ENGINE_NAME, VLK_VERSION_STRING);
        ImGui::Separator();
        ImGui::TextDisabled("C++23 engine: Vulkan renderer, Jolt physics, Lua scripting.");
        ImGui::TextDisabled("Editor (milestone C): viewport preview, gizmos, undo/redo.");
        if (ImGui::Button("Close"))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // Save Scene As: asset-relative path + Save (writes the current scene's
    // serialized tree; re-points Save Scene on success).
    if (ImGui::BeginPopupModal("Save Scene As", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextDisabled("Asset-relative path (resolved against the asset directory):");
        ImGui::SetNextItemWidth(320.0f);
        const bool activated = ImGui::InputText("##scenePath", impl.saveAsPath,
                                                sizeof(impl.saveAsPath),
                                                ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere(-1);
        if (ImGui::Button("Save", ImVec2(120.0f, 0.0f)) || activated) {
            saveSceneAs(impl.saveAsPath);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(120.0f, 0.0f)))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // Save Project As (ED-5): opened here — host-window scope, outside the
    // menu popup stack (same reason as "Save Scene As" above).
    if (openSaveProjectAs) {
        const std::string prefill = impl.projectPath.empty()
            ? std::string("project.vproj")
            : impl.projectPath.filename().string();
        std::snprintf(impl.saveProjectAsPath, sizeof(impl.saveProjectAsPath), "%s",
                      prefill.c_str());
        ImGui::OpenPopup("Save Project As");
    }
    if (ImGui::BeginPopupModal("Save Project As", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextDisabled("Asset-relative path (resolved against the asset directory):");
        ImGui::SetNextItemWidth(320.0f);
        const bool activated = ImGui::InputText("##projectPath", impl.saveProjectAsPath,
                                                sizeof(impl.saveProjectAsPath),
                                                ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere(-1);
        if (ImGui::Button("Save", ImVec2(120.0f, 0.0f)) || activated) {
            saveProjectAs(impl.saveProjectAsPath);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(120.0f, 0.0f)))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // Unsaved-changes prompt (ED-3 scenes, ED-4 scripts, ED-5 project
    // switches + quit): a dirty tab's close request, a project switch over
    // unsaved work, or a quit land here.
    drawClosePromptModal();

    // ED-4 popups (opened in the host window's scope — see pendingTexture-
    // PreviewPath/pendingMeshInfoPath): texture thumbnail + read-only mesh info.
    drawTexturePreview();
    drawMeshInfo();

    const ImGuiID dockspaceId = ImGui::GetID("ValkronEditorDockSpace");
    buildDefaultDockLayout(dockspaceId, viewport->WorkSize.x, viewport->WorkSize.y);
    ImGui::DockSpace(dockspaceId, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_None);
    ImGui::End();
}

/// Installs the initial dock layout (left: hierarchy over the asset browser,
/// right: inspector, center: viewport + script editor, bottom: stats) unless
/// a layout already exists (imgui.ini persistence or the user's own
/// arrangement).
void Editor::buildDefaultDockLayout(uint32_t dockspaceId, float width, float height) {
    if (ImGui::DockBuilderGetNode(dockspaceId) != nullptr)
        return;

    ImGui::DockBuilderRemoveNode(dockspaceId);
    ImGui::DockBuilderAddNode(dockspaceId, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspaceId, ImVec2(width, height));

    ImGuiID left = 0;
    ImGuiID leftBottom = 0;
    ImGuiID right = 0;
    ImGuiID bottom = 0;
    ImGuiID center = 0;
    ImGui::DockBuilderSplitNode(dockspaceId, ImGuiDir_Left, 0.20f, &left, &center);
    // ED-4: the asset browser lives BELOW the hierarchy (bottom-left).
    ImGui::DockBuilderSplitNode(left, ImGuiDir_Down, 0.35f, &leftBottom, &left);
    ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.26f, &right, &center);
    ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.22f, &bottom, &center);
    ImGui::DockBuilderDockWindow("Hierarchy", left);
    ImGui::DockBuilderDockWindow("Assets", leftBottom);
    ImGui::DockBuilderDockWindow("Inspector", right);
    ImGui::DockBuilderDockWindow("Viewport", center);
    // ED-7: script editing lives INSIDE the Viewport window (inner tab
    // group) — there is no separate "Script Editor" window to dock.
    ImGui::DockBuilderDockWindow("Stats", bottom);
    ImGui::DockBuilderFinish(dockspaceId);
}

// ---------------------------------------------------------------------------
// Panels — scene tabs (ED-3)
// ---------------------------------------------------------------------------

/// The tab bar row at the top of the host window: one tab per open SCENE.
/// ED-7: script tabs moved OUT of this bar — they render in the Viewport
/// window's inner tab group now, so the top bar is scenes-only again.
/// Tab labels stay STABLE across
/// frames (ImGui identifies tab items by their label hash — a label that
/// changes with the dirty state would re-hash and scramble the bar); the
/// unsaved dot is ImGui's built-in ImGuiTabItemFlags_UnsavedDocument marker
/// (drawn, no glyph needed). X / middle-click set *p_open = false for one
/// frame → the close is requested then. Scene tabs are the SceneManager's
/// (ED-3).
void Editor::drawSceneTabBar() {
    Impl& impl = *impl_;
    SceneManager& scenes = SceneManager::get();
    const int sceneCount = scenes.tabCount();
    if (sceneCount == 0)
        return;

    /// Index of the SCENE tab the user CLICKED this frame, -1 = none.
    /// ImGui's own
    /// reported selection is NOT used for activation: it lags the engine
    /// (SetSelected catch-up, bar rebuilds after a project switch) — treating
    /// a selection change as a click queued a switch EVERY FRAME and made the
    /// two selections chase each other forever.
    int uiClicked = -1;
    if (ImGui::BeginTabBar("SceneTabs", ImGuiTabBarFlags_None)) {
        // ED-7 evidence (verification runs): this bar draws the SceneManager's
        // scene tabs ONLY — script tabs live in the Viewport's inner tab group.
        if (impl.tabDebugArmed && !impl.topBarLogged) {
            impl.topBarLogged = true;
            VLK_LOG_INFO("Editor: tab-debug top tab bar draws {} SCENE tab(s) only — "
                         "script tabs are Viewport-only (ED-7)",
                         sceneCount);
        }
        for (int index = 0; index < sceneCount; ++index) {
            const SceneTab* tab = scenes.tab(index);
            if (!tab)
                continue;
            // Stable label: title() minus the dirty suffix (the dot is the
            // UnsavedDocument flag — the label string itself must never
            // change; ImGui identifies tab items by their label hash).
            const std::string label = tabBarLabel(*tab);
            ImGuiTabItemFlags flags = ImGuiTabItemFlags_None;
            if (tab->dirty)
                flags |= ImGuiTabItemFlags_UnsavedDocument;
            // Follow out-of-band activations (project restore / tests /
            // verification hooks): the engine's active tab is forced into
            // the bar's selection. ED-7: unconditionally now — script tabs
            // no longer share this bar (no selection to fight).
            if (index == scenes.activeIndex())
                flags |= ImGuiTabItemFlags_SetSelected;
            // The X button / middle-click flip *p_open to false for one
            // frame — the close is requested then (queued to the boundary).
            // While the unsaved prompt is up the modal blocks further
            // input, so no close can fire meanwhile.
            bool open = true;
            const bool selected =
                ImGui::BeginTabItem(label.c_str(), &open, flags);
            // Click-to-activate (ED-6.4): checked for EVERY tab, not only the
            // selected one. TabItemEx returns `tab_contents_visible` — FALSE
            // for an unselected tab on the very frame it is clicked (the
            // click only queues the bar's selection via TabBarQueueFocus;
            // BeginTabItem starts returning true from the NEXT frame, when
            // the click is already over). It ItemAdds the tab's rect either
            // way, so IsItemClicked refers to the clicked tab and is exactly
            // the signal the old `if (selected)` gate swallowed.
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                uiClicked = index;
                if (impl.tabDebugArmed)
                    VLK_LOG_INFO("Editor: tab-debug tab bar click: scene tab {} "
                                 "(selected={} engine-active={})",
                                 index, selected, index == scenes.activeIndex());
            }
            if (selected)
                ImGui::EndTabItem();
            if (!open)
                requestCloseTab(index); // X button or middle-click
        }
        ImGui::EndTabBar();
    }

    // Click-to-activate: a real click switches — the scene activates only
    // when it is not already the active one, and the click also selects the
    // Scene tab of the Viewport's inner tab group (ED-7: scene input is
    // live again). The verification hook's clicktab:N runs through the
    // same handler.
    if (uiClicked >= 0)
        handleTabBarClick(uiClicked);
}

/// Resolves a click on the top scene tab bar (ED-7: scene tabs ONLY —
/// script tabs are selected in the Viewport's inner tab group, see
/// selectViewportTab). Shared by the real bar clicks and the clicktab:N
/// hook step.
void Editor::handleTabBarClick(int combinedIndex) {
    Impl& impl = *impl_;
    SceneManager& scenes = SceneManager::get();
    if (combinedIndex < 0)
        return;
    if (combinedIndex >= scenes.tabCount())
        return;
    impl.activeScriptId = -1; // a scene click shows the Scene tab again
    if (combinedIndex != scenes.activeIndex()) {
        VLK_LOG_INFO("Editor: tab bar click activates scene tab {}", combinedIndex);
        activateTab(combinedIndex);
    }
}

/// Save / Don't Save / Cancel for the tab pending a close (opened by
/// requestCloseTab / requestCloseScriptTab on a dirty tab; shared with the
/// verification hook via resolveClosePrompt). ED-4: script tabs share the
/// prompt (closePromptIsScript decides which model the answer applies to).
/// ED-5: the SAME modal fronts project switches (AllTabs) and the app close
/// (Quit) — the answer then applies to every open tab (see the modes).
void Editor::drawClosePromptModal() {
    Impl& impl = *impl_;
    if (!ImGui::BeginPopupModal("Unsaved Changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        return;

    // Resolved elsewhere (the verification hook runs outside this popup's
    // scope): drop the stale modal. Project-switch / quit prompts keep the
    // modal until answered (no per-tab id is set — the mode decides).
    if (impl.closePromptMode == Impl::ClosePromptMode::Tab && impl.closePromptTabId < 0) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }

    switch (impl.closePromptMode) {
        case Impl::ClosePromptMode::Tab:
            ImGui::Text("'%s' has unsaved changes.", impl.closePromptTitle.c_str());
            break;
        case Impl::ClosePromptMode::AllTabs:
            ImGui::Text("'%s' and other open tabs have unsaved changes.",
                        impl.closePromptTitle.c_str());
            ImGui::TextDisabled("The answer applies to ALL open tabs (scenes + scripts).");
            break;
        case Impl::ClosePromptMode::Quit:
            ImGui::Text("'%s' has unsaved changes.", impl.closePromptTitle.c_str());
            ImGui::TextDisabled("Quitting discards ALL unsaved work (scenes, scripts, "
                                "project).");
            break;
    }
    ImGui::Spacing();

    if (ImGui::Button("Save", ImVec2(120.0f, 0.0f))) {
        resolveClosePrompt(0);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Don't Save", ImVec2(120.0f, 0.0f))) {
        resolveClosePrompt(1);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(120.0f, 0.0f))) {
        resolveClosePrompt(2);
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// ---------------------------------------------------------------------------
// Panels — scene I/O
// ---------------------------------------------------------------------------

/// Serializes `scene` into the scene-file document format the loader accepts
/// ({ "scene": { type, name, ..., children } }).
static SerializeNode serializeSceneDocument(Node& scene) {
    SerializeNode sceneTree;
    sceneTree.makeObject();
    {
        Serializer saver(sceneTree, true);
        scene.vlkSerialize(saver);
    }
    SerializeNode document;
    document.makeObject();
    document["scene"] = sceneTree; // same wrapper the scene loader accepts
    return document;
}

void Editor::requestNewScene() {
    // ED-3: New Scene is an in-memory untitled tab (createScene); Save Scene
    // As points it at a file. No disk write until the first save.
    SceneManager& scenes = SceneManager::get();
    const int index = scenes.createScene("TransformNode", "untitled");
    if (index < 0)
        return;
    if (scenes.activeIndex() != index)
        activateTab(index);
    VLK_LOG_INFO("Editor: new scene created as tab {}", index);
}

void Editor::saveTabScene(int index) {
    SceneManager& scenes = SceneManager::get();
    SceneTab* tab = scenes.tab(index);
    Node* scene = tab ? tab->root.get() : nullptr;
    if (scene == nullptr || tab->path.empty())
        return;

    if (fs::writeFileText(tab->path.string(),
                          JsonSerializer::toJson(serializeSceneDocument(*scene), 2))) {
        tab->dirty = false;
        VLK_LOG_INFO("Editor: scene saved to '{}'", tab->path.string());
    } else {
        VLK_LOG_ERROR("Editor: failed to write scene file '{}'", tab->path.string());
    }
}

/// Resolves the unsaved-changes prompt: Save (write, then close),
/// Don't Save (close, discard), Cancel (abort). ED-4: the prompt is shared
/// by scene tabs and script tabs (closePromptIsScript). ED-5: the prompt
/// also fronts project switches (AllTabs — the answer applies to EVERY open
/// tab) and the app close (Quit — Save additionally writes the project).
void Editor::resolveClosePrompt(int choice) {
    Impl& impl = *impl_;
    const Impl::ClosePromptMode mode = impl.closePromptMode;

    if (mode == Impl::ClosePromptMode::Tab) {
        if (impl.closePromptTabId < 0)
            return;

        const uint64_t tabId = static_cast<uint64_t>(impl.closePromptTabId);
        const bool isScript = impl.closePromptIsScript;
        const std::string title = std::move(impl.closePromptTitle);
        impl.closePromptTitle.clear();
        impl.closePromptTabId = -1;
        impl.closePromptIsScript = false;

        if (isScript) {
            for (size_t index = 0; index < impl.scriptTabs.size(); ++index) {
                if (impl.scriptTabs[index].id != tabId)
                    continue;
                switch (choice) {
                    case 0: // Save
                        saveScriptTab(index);
                        queueScriptClose(index);
                        VLK_LOG_INFO("Editor: prompt for script '{}': saved, closing", title);
                        break;
                    case 1: // Don't Save
                        queueScriptClose(index);
                        VLK_LOG_INFO("Editor: prompt for script '{}': discarded, closing", title);
                        break;
                    default: // Cancel
                        VLK_LOG_INFO("Editor: prompt for script '{}': cancelled", title);
                        break;
                }
                return;
            }
            return; // the script tab went away meanwhile
        }

        const int index = SceneManager::get().indexOfTabId(tabId);
        if (index < 0)
            return;

        switch (choice) {
            case 0: // Save
                saveTabScene(index);
                queueCloseTab(index);
                VLK_LOG_INFO("Editor: prompt for '{}': saved, closing tab {}", title, index);
                break;
            case 1: // Don't Save
                queueCloseTab(index);
                VLK_LOG_INFO("Editor: prompt for '{}': discarded, closing tab {}", title, index);
                break;
            default: // Cancel
                VLK_LOG_INFO("Editor: prompt for '{}': cancelled", title);
                break;
        }
        return;
    }

    // Project switch (AllTabs) / quit (Quit): the answer applies to every
    // open tab.
    const std::string title = std::move(impl.closePromptTitle);
    impl.closePromptTitle.clear();
    impl.closePromptTabId = -1;
    impl.closePromptMode = Impl::ClosePromptMode::Tab;

    if (choice == 2) { // Cancel: abort the pending switch / quit — nothing closed
        impl.pendingProject = {};
        impl.pendingQuit = false;
        VLK_LOG_INFO("Editor: prompt for '{}': cancelled", title);
        return;
    }

    if (choice == 0) { // Save: every file-backed tab, then the project shape
        SceneManager& scenes = SceneManager::get();
        for (int index = 0; index < scenes.tabCount(); ++index) {
            if (SceneTab* tab = scenes.tab(index); tab && tab->dirty)
                saveTabScene(index);
        }
        for (size_t index = 0; index < impl.scriptTabs.size(); ++index) {
            if (impl.scriptTabs[index].dirty)
                saveScriptTab(index);
        }
        if (impl.pendingQuit)
            saveProject(); // persist the session shape too (no-op without a path)
    }

    queueCloseAllTabs();

    if (impl.pendingQuit) {
        impl.pendingQuit = false;
        VLK_LOG_INFO("Editor: prompt for '{}': quitting", title);
        if (impl.quitCallback)
            impl.quitCallback();
        else
            VLK_LOG_WARN("Editor: prompt quit without a quit callback");
    }
}

void Editor::saveCurrentScene() {
    saveTabScene(SceneManager::get().activeIndex());
}

/// Save Scene As: writes the current scene's serialized tree to an
/// asset-relative path; a successful write re-points "Save Scene" there.
void Editor::saveSceneAs(std::string_view relativePath) {
    Node* scene = SceneManager::get().currentScene();
    if (scene == nullptr)
        return;
    const std::string trimmed = trimmedCopy(relativePath);
    if (trimmed.empty()) {
        VLK_LOG_WARN("Editor: Save Scene As requires a path");
        return;
    }

    const std::filesystem::path path = fs::Paths::assetPath(trimmed);
    if (fs::writeFileText(path.string(),
                          JsonSerializer::toJson(serializeSceneDocument(*scene), 2))) {
        SceneManager::get().setCurrentScenePath(path);
        if (SceneTab* tab = SceneManager::get().activeTab())
            tab->dirty = false; // saved state on disk
        VLK_LOG_INFO("Editor: scene saved to '{}'", path.string());
    } else {
        VLK_LOG_ERROR("Editor: failed to write scene file '{}'", path.string());
    }
}

// ---------------------------------------------------------------------------
// Panels — project I/O (ED-5)
// ---------------------------------------------------------------------------

/// Queues a close for every open scene + script tab. Used by the project
/// switch / quit handoffs AFTER the unsaved prompt resolved (or when there
/// is nothing unsaved) — never mid-prompt, so Cancel can still abort.
void Editor::queueCloseAllTabs() {
    Impl& impl = *impl_;
    SceneManager& scenes = SceneManager::get();
    const int count = scenes.tabCount();
    for (int index = 0; index < count; ++index)
        queueCloseTab(index);
    for (size_t index = 0; index < impl.scriptTabs.size(); ++index)
        queueScriptClose(index);
}

/// File > New Project: closes every open tab and resets to a fresh untitled
/// project. The closes + the switch apply at the frame boundary (the
/// pendingProject op runs after the queued tab/script closes).
void Editor::requestNewProject() {
    Impl& impl = *impl_;
    if (impl.playState != PlayState::Stopped)
        stop(); // a project switch ends the play session (like a tab switch)

    if (impl.initialized && (impl.anySceneTabDirty() || impl.anyScriptTabDirty())) {
        // One shared prompt; the answer applies to ALL open tabs (Save saves
        // every file-backed tab, Cancel aborts the switch).
        impl.pendingProject = {Impl::PendingProjectOp::Kind::New, {}};
        impl.closePromptMode = Impl::ClosePromptMode::AllTabs;
        impl.closePromptTitle = impl.firstUnsavedTitle();
        // Host-window scope: the modal is begun in drawMainWindow.
        ImGui::OpenPopup("Unsaved Changes");
        VLK_LOG_INFO("Editor: new project requested over unsaved tabs ('{}') — prompting",
                     impl.closePromptTitle);
        return;
    }

    impl.pendingProject = {Impl::PendingProjectOp::Kind::New, {}};
    queueCloseAllTabs();
    VLK_LOG_INFO("Editor: new project requested ({} tab(s) queued to close)",
                 SceneManager::get().tabCount());
}

/// File > Open Project / recents / a .vproj double-click in the browser:
/// closes every open tab (one shared unsaved prompt when needed), then reads
/// the .vproj and restores its scene tabs + active scene (applied at the
/// frame boundary).
void Editor::requestOpenProject(const std::filesystem::path& file) {
    Impl& impl = *impl_;
    std::filesystem::path target = file.is_relative() ? fs::Paths::assetPath(file.string())
                                                      : file.lexically_normal();
    if (!fs::fileExists(target.string())) {
        VLK_LOG_ERROR("Editor: project file '{}' does not exist", target.string());
        return;
    }

    if (impl.playState != PlayState::Stopped)
        stop(); // a project switch ends the play session (like a tab switch)

    if (impl.initialized && (impl.anySceneTabDirty() || impl.anyScriptTabDirty())) {
        // One shared prompt; the answer applies to ALL open tabs.
        impl.pendingProject = {Impl::PendingProjectOp::Kind::Open, std::move(target)};
        impl.closePromptMode = Impl::ClosePromptMode::AllTabs;
        impl.closePromptTitle = impl.firstUnsavedTitle();
        // Host-window scope: the modal is begun in drawMainWindow.
        ImGui::OpenPopup("Unsaved Changes");
        VLK_LOG_INFO("Editor: open project '{}' over unsaved tabs ('{}') — prompting",
                     impl.pendingProject.path.string(), impl.closePromptTitle);
        return;
    }

    impl.pendingProject = {Impl::PendingProjectOp::Kind::Open, std::move(target)};
    queueCloseAllTabs();
    VLK_LOG_INFO("Editor: open project '{}' — closing {} tab(s) first",
                 impl.pendingProject.path.string(), SceneManager::get().tabCount());
}

/// File > Save Project: writes the session shape (open scene tabs in tab
/// order, active index, name) + recents to the current project file. The
/// SCENES' CONTENT is not touched (scene saves go through File > Save
/// Scene); untitled in-memory tabs are not persisted. No-op before the
/// first saveProjectAs().
void Editor::saveProject() {
    Impl& impl = *impl_;
    if (impl.projectPath.empty()) {
        VLK_LOG_WARN("Editor: Save Project needs a file — use Save Project As...");
        return;
    }
    Project::touchRecent(impl.project, impl.projectPath);
    const ProjectData data = impl.captureProjectData();
    if (Project::save(impl.projectPath, data)) {
        impl.savedProject = data;
        VLK_LOG_INFO("Editor: project '{}' saved to '{}'", data.name,
                     impl.projectPath.string());
    }
}

/// File > Save Project As...: writes the session shape to `path`
/// (asset-relative or absolute; ".vproj" appended when missing) and re-points
/// Save Project there. A still-default project name adopts the file stem so
/// the title bar reflects the file.
void Editor::saveProjectAs(std::string_view path) {
    Impl& impl = *impl_;
    const std::string trimmed = trimmedCopy(path);
    if (trimmed.empty()) {
        VLK_LOG_WARN("Editor: Save Project As requires a path");
        return;
    }
    std::string withExtension = trimmed;
    if (fs::extension(withExtension) != "vproj")
        withExtension += ".vproj";
    std::filesystem::path target(withExtension);
    target = target.is_relative() ? fs::Paths::assetPath(withExtension)
                                  : target.lexically_normal();

    if (impl.project.name == ProjectData{}.name)
        impl.project.name = target.stem().string();

    Project::touchRecent(impl.project, target);
    const ProjectData data = impl.captureProjectData();
    if (Project::save(target, data)) {
        impl.projectPath = target.lexically_normal();
        impl.projectActive = true;
        impl.savedProject = data;
        VLK_LOG_INFO("Editor: project '{}' saved to '{}'", data.name, target.string());
    }
}

/// File > Quit: with unsaved work (dirty scene/script tabs, or an active
/// project whose shape differs from its file) the shared unsaved-changes
/// prompt runs first — Save writes every file-backed scene/script + the
/// project, Don't Save discards everything, Cancel stays. Clean sessions
/// quit directly; headless (no prompt UI) always quits directly.
void Editor::requestQuit() {
    Impl& impl = *impl_;
    const bool unsaved = impl.anySceneTabDirty() || impl.anyScriptTabDirty() ||
                         impl.projectShapeDirty();
    if (unsaved && impl.initialized) {
        impl.pendingQuit = true;
        impl.closePromptMode = Impl::ClosePromptMode::Quit;
        impl.closePromptTitle = impl.firstUnsavedTitle();
        // Host-window scope: the modal is begun in drawMainWindow.
        ImGui::OpenPopup("Unsaved Changes");
        VLK_LOG_INFO("Editor: quit requested over unsaved work ('{}') — prompting",
                     impl.closePromptTitle);
        return;
    }
    if (impl.quitCallback)
        impl.quitCallback();
    else
        VLK_LOG_WARN("Editor: no quit callback wired; ignoring Quit");
}

/// The right-aligned menu-bar project title: "name — file.vproj" once a
/// project file backs the session ("name" alone before that), an asterisk
/// while the session shape is unsaved.
void Editor::drawProjectTitle() {
    Impl& impl = *impl_;
    std::string title = impl.project.name;
    if (!impl.projectPath.empty())
        title += std::format(" \u2014 {}", impl.projectPath.filename().string());
    if (impl.projectShapeDirty())
        title += " *";
    const ImVec2 size = ImGui::CalcTextSize(title.c_str());
    const float pad = ImGui::GetStyle().FramePadding.x;
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - size.x - pad);
    ImGui::TextDisabled("%s", title.c_str());
}

/// The pending project switch (New/Open), applied AFTER the queued tab/script
/// closes drained every tab — same frame boundary, same GPU-lifetime rules
/// (the switch attaches a fresh tree). Open reads the .vproj, opens each
/// stored scene as a tab (missing files are skipped with a warning) and
/// activates the stored active scene (clamped to the last tab that opened).
void Editor::applyPendingProjectOp() {
    Impl& impl = *impl_;
    if (impl.pendingProject.kind == Impl::PendingProjectOp::Kind::None)
        return;
    SceneManager& scenes = SceneManager::get();
    if (scenes.tabCount() > 0 || !impl.scriptTabs.empty())
        return; // tabs still draining — retry at the next boundary

    const bool open = impl.pendingProject.kind == Impl::PendingProjectOp::Kind::Open;
    const std::filesystem::path path = impl.pendingProject.path;
    impl.pendingProject = {};

    if (!open) { // New: fresh untitled session (tabs are gone already)
        impl.project = ProjectData{};
        impl.projectPath.clear();
        impl.projectActive = true;
        impl.savedProject = impl.project;
        impl.selected = nullptr;
        VLK_LOG_INFO("Editor: new project started");
        return;
    }

    ProjectData data;
    if (!Project::load(path, data)) {
        VLK_LOG_ERROR("Editor: project '{}' could not be opened", path.string());
        return; // the (now empty) session stays; the user can retry
    }

    impl.selected = nullptr;
    std::vector<int> opened;
    opened.reserve(data.openScenes.size());
    for (const std::string& entry : data.openScenes) {
        const std::filesystem::path scenePath = Project::resolveKey(entry);
        const int index = scenes.openScene(scenePath);
        if (index >= 0) {
            opened.push_back(index);
        } else {
            VLK_LOG_WARN("Editor: project '{}': scene '{}' could not be opened (skipped)",
                         path.string(), entry);
        }
    }

    impl.project = std::move(data);
    impl.projectPath = path.lexically_normal();
    impl.projectActive = true;
    Project::touchRecent(impl.project, impl.projectPath); // File > Open Recent Project

    int target = impl.project.activeScene;
    if (target < 0 || target >= static_cast<int>(opened.size()))
        target = static_cast<int>(opened.size()) - 1; // clamp after skips
    if (target >= 0)
        scenes.activateScene(opened[static_cast<size_t>(target)]);

    // The normalized baseline: the shape AS the session now holds it (a
    // hand-written file with different path spellings reads back clean).
    impl.savedProject = impl.captureProjectData();
    VLK_LOG_INFO("Editor: project '{}' opened from '{}' ({} scene tab(s), active {})",
                 impl.project.name, path.string(), opened.size(),
                 impl.savedProject.activeScene);
}

// ---------------------------------------------------------------------------
// Panels — hierarchy
// ---------------------------------------------------------------------------

void Editor::drawHierarchyPanel() {
    Impl& impl = *impl_;
    if (!impl.showHierarchy)
        return;

    ImGui::SetNextWindowSize(ImVec2(280.0f, 420.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin("Hierarchy");
    // Stale selections (destroyed by a scene switch / delete) are cleared by
    // render()'s full-tree check — a collapsed parent here must not lose the
    // selection.
    if (impl.sceneRoot == nullptr)
        ImGui::TextDisabled("No scene root set");
    else
        drawHierarchyNode(impl.sceneRoot);
    ImGui::End();
}

void Editor::drawHierarchyNode(Node* node) {
    Impl& impl = *impl_;
    const bool isLeaf = node->children().empty();
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow |
                               ImGuiTreeNodeFlags_OpenOnDoubleClick |
                               ImGuiTreeNodeFlags_SpanFullWidth;
    if (isLeaf)
        flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (node == impl.selected)
        flags |= ImGuiTreeNodeFlags_Selected;

    ImGui::PushID(static_cast<const void*>(node));
    const std::string label = std::format("{}  ({})", node->name(), node->vlkTypeName());
    const bool opened = ImGui::TreeNodeEx("##row", flags, "%s", label.c_str());

    // Row click selects (a header toggle click must not steal the selection).
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
        impl.selected = node;

    drawNodeContextMenu(node);
    drawNodeDragDrop(node);

    // Enabled toggle on the row.
    ImGui::SameLine();
    bool enabled = node->isEnabled();
    if (ImGui::Checkbox("##enabled", &enabled))
        node->setEnabled(enabled);

    if (!isLeaf && opened) {
        for (const auto& child : node->children())
            drawHierarchyNode(child.get());
        ImGui::TreePop();
    }
    ImGui::PopID();
}

void Editor::drawNodeContextMenu(Node* node) {
    Impl& impl = *impl_;
    if (!ImGui::BeginPopupContextItem("node_ctx"))
        return;

    ImGui::TextDisabled("%s", node->vlkTypeName());
    ImGui::Separator();

    if (ImGui::BeginMenu("Add Child")) {
        for (const std::string& typeName : sortedNodeTypeNames()) {
            if (ImGui::MenuItem(typeName.c_str()))
                addChild(node, typeName);
        }
        ImGui::EndMenu();
    }

    // The engine root (no parent) and the active scene root are not
    // deletable; everything else is destroyed at the frame boundary.
    const bool deletable = node->parent() != nullptr &&
                           node != SceneManager::get().currentScene();
    if (ImGui::MenuItem("Delete", nullptr, /*selected=*/false, deletable))
        impl.pendingOps.push_back({Impl::PendingOp::Kind::Delete, node, nullptr});

    ImGui::EndPopup();
}

void Editor::drawNodeDragDrop(Node* node) {
    Impl& impl = *impl_;
    if (ImGui::BeginDragDropSource()) {
        ImGui::SetDragDropPayload(kNodePayloadType, &node, sizeof(Node*));
        ImGui::Text("%s", node->name().c_str());
        ImGui::EndDragDropSource();
    }
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kNodePayloadType)) {
            Node* dragged = *static_cast<Node* const*>(payload->Data);
            // Cycle guard: the drop target must not live inside the dragged
            // subtree, and the engine root (no parent) cannot be moved.
            if (dragged != nullptr && dragged != node && dragged->parent() != nullptr &&
                !node->isDescendantOf(dragged)) {
                impl.pendingOps.push_back({Impl::PendingOp::Kind::Reparent, dragged, node});
            }
        }
        ImGui::EndDragDropTarget();
    }
}

void Editor::addChild(Node* parent, const std::string& typeName) {
    std::shared_ptr<Node> child = NodeTypeRegistry::get().createNode(typeName);
    if (!child) {
        VLK_LOG_WARN("Editor: node type '{}' is not registered", typeName);
        return;
    }
    if (child->name().empty())
        child->setName(typeName);
    parent->addChild(std::move(child));
    VLK_LOG_INFO("Editor: added '{}' under '{}'", typeName, parent->name());
    impl_->selected = parent->children().back().get();
    impl_->markActiveTabDirty();
}

// ---------------------------------------------------------------------------
// Panels — inspector
// ---------------------------------------------------------------------------

void Editor::drawInspectorPanel() {
    Impl& impl = *impl_;
    if (!impl.showInspector)
        return;

    ImGui::SetNextWindowSize(ImVec2(320.0f, 420.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin("Inspector");

    Node* node = impl.selected;
    if (node == nullptr) {
        ImGui::TextDisabled("Select a node in the hierarchy");
        ImGui::End();
        return;
    }

    ImGui::Text("%s", node->vlkTypeName());
    ImGui::Separator();

    // Snapshot the node's serialized state. Widgets edit the tree; any edit
    // is applied back onto the node (deserialize round-trip — missing keys
    // leave values untouched, so partial edits are safe).
    {
        SerializeNode snapshot;
        snapshot.makeObject();
        Serializer saver(snapshot, true);
        node->vlkSerialize(saver);
        impl.inspectorTree = std::move(snapshot);
    }

    impl.editedThisFrame = false;
    impl.commitPhysicsNow = false;

    // Editable widgets over everything except the structural keys; "type" is
    // shown read-only, scripts/children/connections get summaries below.
    for (auto& [key, value] : impl.inspectorTree.asObject()) {
        if (key == "type") {
            ImGui::TextDisabled("type: %s", value.asStringSafe().c_str());
            continue;
        }
        if (key == "scripts" || key == "children" || key == "connections")
            continue;
        if (drawInspectorValue(key.c_str(), value, node) && ImGui::IsItemDeactivatedAfterEdit())
            impl.commitPhysicsNow = true;
    }

    // Read-only summaries for the parts the generic widgets cannot safely
    // edit (applying them back would duplicate scripts/children).
    if (const SerializeNode* scripts = impl.inspectorTree.find("scripts");
        scripts != nullptr && scripts->isArray()) {
        ImGui::Separator();
        ImGui::TextDisabled("scripts (%d):", static_cast<int>(scripts->size()));
        for (size_t index = 0; index < scripts->size(); ++index) {
            const SerializeNode* entry = scripts->at(index);
            if (entry != nullptr && entry->isObject()) {
                const SerializeNode* type = entry->find("type");
                ImGui::BulletText("%s", type != nullptr ? type->asStringSafe().c_str() : "?");
            }
        }
    }
    ImGui::Separator();
    ImGui::TextDisabled("children: %zu", node->children().size());

    // Round-trip: drop the structural keys, then re-apply the rest onto the
    // node (name/enabled/subclass properties; scripts/children untouched).
    if (impl.editedThisFrame) {
        impl.inspectorTree.asObject().erase("scripts");
        impl.inspectorTree.asObject().erase("children");
        impl.inspectorTree.asObject().erase("connections");
        Serializer loader(impl.inspectorTree, false);
        node->vlkSerialize(loader);
        if (dynamic_cast<RigidBodyNode*>(node) != nullptr)
            impl.physicsEditPending = true;
        impl.markActiveTabDirty(); // inspector edit / property apply
    }

    // A transform widget's drag just ended: the round-trip above has already
    // written the committed values onto the node, so closing the pending undo
    // snapshot now captures the final state exactly once per interaction.
    if (impl.inspectorDeactivated)
        impl.commitTransformEdit();
    impl.inspectorDeactivated = false;

    // Physics bodies only pick up re-created state (created in onStart with
    // the serialized description): commit edited body fields by restarting
    // the node once the drag/interaction ends.
    if (impl.physicsEditPending && (impl.commitPhysicsNow || !impl.editedThisFrame)) {
        restartRigidBody(node);
        impl.physicsEditPending = false;
    }

    ImGui::End();
}

/// Recursive widget builder for one SerializeNode value. Returns true when
/// the value was edited this frame. Transform triples (position/rotation/
/// scale) open an undo snapshot on activation so each widget drag produces
/// exactly one history entry.
bool Editor::drawInspectorValue(const char* label, SerializeNode& value, Node* node) {
    Impl& impl = *impl_;
    switch (value.type()) {
        case SerializeNode::Type::Bool: {
            bool v = value.asBool();
            if (ImGui::Checkbox(label, &v)) {
                value = v;
                impl.editedThisFrame = true;
                return true;
            }
            return false;
        }
        case SerializeNode::Type::Int: {
            int v = static_cast<int>(value.asInt());
            if (ImGui::InputInt(label, &v)) {
                value = static_cast<int64_t>(v);
                impl.editedThisFrame = true;
                return true;
            }
            return false;
        }
        case SerializeNode::Type::Float: {
            float v = static_cast<float>(value.asFloat());
            if (ImGui::DragFloat(label, &v, 0.1f)) {
                value = static_cast<double>(v);
                impl.editedThisFrame = true;
                return true;
            }
            return false;
        }
        case SerializeNode::Type::String: {
            char buffer[256];
            std::snprintf(buffer, sizeof(buffer), "%s", value.asString().c_str());
            if (ImGui::InputText(label, buffer, sizeof(buffer))) {
                value = std::string(buffer);
                impl.editedThisFrame = true;
                return true;
            }
            return false;
        }
        case SerializeNode::Type::Array: {
            // A triple of numbers is the engine's glm::vec3 form: one widget.
            if (isNumericArray(value) && value.size() == 3) {
                float v[3] = {static_cast<float>(value.asArray()[0].asFloat()),
                              static_cast<float>(value.asArray()[1].asFloat()),
                              static_cast<float>(value.asArray()[2].asFloat())};
                const bool changed = ImGui::DragFloat3(label, v, 0.1f);
                if (changed) {
                    value.asArray()[0] = static_cast<double>(v[0]);
                    value.asArray()[1] = static_cast<double>(v[1]);
                    value.asArray()[2] = static_cast<double>(v[2]);
                    impl.editedThisFrame = true;
                }
                // Undo bookkeeping: snapshot the untouched transform when the
                // widget grabs the mouse, close it when the drag ends (the
                // panel closes after this frame's round-trip).
                if (isTransformKey(label)) {
                    if (ImGui::IsItemActivated())
                        impl.beginTransformEdit(node);
                    if (ImGui::IsItemDeactivatedAfterEdit())
                        impl.inspectorDeactivated = true;
                }
                return changed;
            }

            // Generic list: one entry widget per element (fixed size —
            // resizing would break the node's deserialize expectations).
            const int count = static_cast<int>(value.size());
            const bool opened =
                ImGui::TreeNode(label, "%s  [%d]", label, count);
            if (opened) {
                for (int index = 0; index < count; ++index) {
                    SerializeNode& element = value.asArray()[static_cast<size_t>(index)];
                    ImGui::PushID(index);
                    const std::string elementLabel = std::format("[{}]", index);
                    drawInspectorValue(elementLabel.c_str(), element, node);
                    ImGui::PopID();
                }
                ImGui::TreePop();
            }
            return false;
        }
        case SerializeNode::Type::Object: {
            const bool opened = ImGui::TreeNode(label, "%s", label);
            if (opened) {
                for (auto& [childKey, childValue] : value.asObject())
                    drawInspectorValue(childKey.c_str(), childValue, node);
                ImGui::TreePop();
            }
            return false;
        }
        case SerializeNode::Type::Null:
        default:
            ImGui::TextDisabled("%s: (null)", label);
            return false;
    }
}

/// Re-creates a started RigidBodyNode's physics body so edited body fields
/// (mass, shape, velocity, ...) take effect. detachFromParent() runs the
/// destroy cascade (body removed); addChild() restarts the subtree (body
/// re-created from the edited description at the node's current transform).
void Editor::restartRigidBody(Node* node) {
    RigidBodyNode* body = dynamic_cast<RigidBodyNode*>(node);
    if (body == nullptr || !body->isStarted() || !body->parent() ||
        body->bodyId() == kInvalidPhysicsBody)
        return;

    Node* parent = body->parent();
    std::shared_ptr<Node> detached = body->detachFromParent();
    if (detached) {
        parent->addChild(std::move(detached));
        VLK_LOG_INFO("Editor: restarted body '{}' to apply edited fields", body->name());
    }
}

// ---------------------------------------------------------------------------
// Panels — play/stop transport (ED-2)
// ---------------------------------------------------------------------------

/// The transport toolbar row (top of the Viewport panel): Play/Pause toggle
/// + Stop + the state label. Plain-text labels: the default ImGui font has
/// no transport glyphs (▶/⏸/⏹ would render as tofu).
///
/// Structural-ops policy (spec choice): editing stays fully allowed during a
/// play session — inspector edits, deletes and reparents all affect the live
/// run and are DISCARDED when Stop restores the pre-play snapshot. The hint
/// below tells the user; nothing is disabled.
// ---------------------------------------------------------------------------
// Icons (ED-9)
// ---------------------------------------------------------------------------

/// ED-9: resolves one icon slot through the IconCache (manifest lazy-load on
/// the first slot of the session).
IconCache::Resolved Editor::ensureIcon(const char* iconName) {
    Impl& impl = *impl_;
    impl.ensureIconManifest();
    return impl.icons.ensure(iconName, impl.renderer);
}

/// ED-9: the image part of an icon slot — vertically centered on the current
/// text line (the row/popup line the caller positioned the cursor on);
/// `restoreTextY` puts the cursor back on the text baseline afterwards so a
/// following SameLine text stays aligned.
void Editor::drawIconImage(const IconCache::Resolved& icon, bool restoreTextY) {
    if (icon.state != IconCache::State::Ready || icon.descriptorSet == nullptr)
        return;
    const float size = static_cast<float>(icon.displaySize);
    const float textY = ImGui::GetCursorPosY();
    ImGui::SetCursorPosY(textY + (ImGui::GetFrameHeight() - size) * 0.5f);
    const ImTextureID texture =
        static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(icon.descriptorSet));
    ImGui::Image(texture, ImVec2(size, size));
    ImGui::SameLine();
    ImGui::SetCursorPosY(restoreTextY ? textY : ImGui::GetCursorPosY());
}

IconButtonResult Editor::iconButton(const char* id, const char* iconName,
                                    const char* tooltip, float width) {
    return iconButton(id, ensureIcon(iconName), tooltip, width);
}

/// ED-9: an icon-only button — the button IS the image (ImGui::ImageButton in
/// the fixed `width` slot, or content-sized when width == 0) + a hover
/// tooltip. `drawn == false` when the icon is unavailable: the caller renders
/// its pre-ED-9 text button as the text fallback instead (a same-sized text
/// button keeps the toolbar layout stable across the swap).
IconButtonResult Editor::iconButton(const char* id, const IconCache::Resolved& icon,
                                    const char* tooltip, float width) {
    IconButtonResult result;
    if (icon.state != IconCache::State::Ready || icon.descriptorSet == nullptr)
        return result; // not drawn — the caller's text fallback runs

    // The overlay idiom: a textless button sized to the icon (or the
    // requested slot width), the image drawn over its frame, vertically (and
    // for wider slots horizontally) centered. The image claims no click
    // area — the button beneath stays the hovered/activated item.
    const float size = static_cast<float>(icon.displaySize);
    const ImVec2 pad = ImGui::GetStyle().FramePadding;
    const float slot = width > 0.0f ? width : size + pad.x * 2.0f;
    result.drawn = true;
    result.clicked = ImGui::Button(id, ImVec2(slot, 0.0f));
    ImGui::SetItemTooltip("%s", tooltip);
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    const ImTextureID texture =
        static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(icon.descriptorSet));
    ImGui::SetCursorScreenPos(ImVec2(min.x + (slot - size) * 0.5f,
                                     min.y + (max.y - min.y - size) * 0.5f));
    ImGui::Image(texture, ImVec2(size, size));
    return result;
}

/// ED-9: Help > Reload Icons — re-reads the manifest + re-resolves every icon
/// from disk (hot swap: overwrite a PNG file, then this; also lifts text
/// fallbacks once missing files are restored). GPU quiesce + texture-cache
/// invalidation + deferred set frees are the reload internals (IconCache).
void Editor::reloadIcons() {
    Impl& impl = *impl_;
    impl.ensureIconManifest();
    const size_t count = impl.icons.reload({}, impl.renderer);
    if (count == 0)
        VLK_LOG_WARN("Editor: Reload Icons changed nothing (the previous manifest "
                     "stays active)");
}

void Editor::drawPlayToolbar() {
    Impl& impl = *impl_;

    const bool playing = impl.playState == PlayState::Playing;
    // ED-9: the transport buttons are ICON buttons while the icon set is
    // loaded — tooltip-only (no inline text label): the state text right of
    // the buttons ("Stopped/Playing/Paused" + hints) carries the state, the
    // tooltip names the action. An unavailable icon (missing PNG, failed
    // decode) keeps the pre-ED-9 TEXT button in the same slot — the text
    // fallback.
    const IconButtonResult playButton = iconButton(
        "##transport", playing ? "pause" : "play",
        playing ? "Pause (freeze the simulation)" : "Play (snapshot the scene and run)");
    if (playButton.drawn ? playButton.clicked
                         : ImGui::Button(playing ? "Pause" : "Play")) {
        if (playing)
            pause();
        else
            play();
    }
    ImGui::SameLine();
    // Stop outside a play session is a no-op — the button is disabled there.
    ImGui::BeginDisabled(impl.playState == PlayState::Stopped);
    const IconButtonResult stopButton =
        iconButton("##transportStop", "stop", "Stop (restore the pre-play snapshot)");
    if (stopButton.drawn ? stopButton.clicked : ImGui::Button("Stop"))
        stop();
    ImGui::EndDisabled();

    ImGui::SameLine();
    switch (impl.playState) {
        case PlayState::Stopped: {
            const bool noScene = SceneManager::get().currentScene() == nullptr;
            ImGui::TextDisabled(noScene ? "Stopped (no scene)" : "Stopped");
            break;
        }
        case PlayState::Playing:
            ImGui::Text("Playing");
            ImGui::SameLine();
            ImGui::TextDisabled("(edits affect the live run — discarded on Stop)");
            break;
        case PlayState::Paused:
            ImGui::Text("Paused");
            ImGui::SameLine();
            ImGui::TextDisabled("(simulation frozen — edits discarded on Stop)");
            break;
    }
}

// ---------------------------------------------------------------------------
// Panels — viewport (milestone C: preview, editor camera, gizmos)
// ---------------------------------------------------------------------------

/// Wraps the scene target's color view into an ImGui texture descriptor set
/// (cached per view + pass-runtime generation). The Vulkan side of this lives
/// here because the renderer must not include imgui headers; the renderer
/// only hands out the raw view/sampler via getOffscreenView(). Returns false
/// while the active pipeline has no such target (e.g. the default
/// single-pass pipeline renders straight into the swapchain).
bool Editor::refreshViewportPreview(float outRect[4]) {
    Impl& impl = *impl_;
    outRect[0] = outRect[1] = outRect[2] = outRect[3] = 0.0f;

    Renderer::OffscreenViewInfo info;
    const bool hasTarget =
        impl.renderer->getOffscreenView(kSceneColorTarget, info) && info.imageView != nullptr;
    if (!hasTarget) {
        // The target vanished (pipeline change): drop the cached texture.
        if (impl.preview.set != VK_NULL_HANDLE) {
            impl.freeTextureSetSoon(impl.preview.set);
            impl.preview = {};
        }
        return false;
    }

    // Re-wrap when the view identity changed (target recreation — the old
    // VkImageView is gone; a descriptor set pointing at it must be freed —
    // deferred, see freeTextureSetSoon).
    if (impl.preview.set == VK_NULL_HANDLE || impl.preview.imageView != info.imageView ||
        impl.preview.generation != info.generation) {
        if (impl.preview.set != VK_NULL_HANDLE)
            impl.freeTextureSetSoon(impl.preview.set);
        impl.preview.set = ImGui_ImplVulkan_AddTexture(static_cast<VkImageView>(info.imageView),
                                                       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        impl.preview.imageView = info.imageView;
        impl.preview.generation = info.generation;
        impl.preview.width = info.width;
        impl.preview.height = info.height;
        VLK_LOG_INFO("Editor: viewport preview bound to '{}' ({}x{}, generation {})",
                     kSceneColorTarget, info.width, info.height, info.generation);
    }

    // Letterbox the image inside the remaining content area at the target's
    // aspect ratio (the preview shows the scene pass's output 1:1).
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float targetWidth = static_cast<float>(impl.preview.width);
    const float targetHeight = static_cast<float>(impl.preview.height);
    const float aspect = targetWidth > 0.0f && targetHeight > 0.0f
        ? targetWidth / targetHeight
        : (impl.imageSize.y > 0.0f ? impl.imageSize.x / impl.imageSize.y : 0.0f);
    ImVec2 size = letterboxSize(avail, aspect);
    if (size.x < 1.0f || size.y < 1.0f)
        return false;

    const float offsetX = std::max(0.0f, (avail.x - size.x) * 0.5f);
    const float offsetY = std::max(0.0f, (avail.y - size.y) * 0.5f);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + offsetX);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + offsetY);
    ImGui::Image(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(impl.preview.set)), size);

    const ImVec2 min = ImGui::GetItemRectMin();
    impl.imageMin = min;
    impl.imageSize = size;
    impl.imageHovered = ImGui::IsItemHovered();
    outRect[0] = min.x;
    outRect[1] = min.y;
    outRect[2] = size.x;
    outRect[3] = size.y;
    return true;
}

/// Per-frame fly-camera update (ED-6.5). The fly gesture — RMB look,
/// WASD+QE move, wheel dolly — is ALWAYS live while the cursor is over the
/// preview image (the "Fly camera" checkbox is gone) and drives the ACTIVE
/// camera `target`: the scene's CameraNode when one exists and playback is
/// off, else the editor-owned standalone camera. BINDING is the caller's job
/// (ED-8.1: the routing in bindCameras() runs right after this and decides
/// which view gets which camera); the binding sticks because it happens
/// after the app's own onRender setCamera of the same frame (the camera UBO
/// is uploaded in the NEXT beginFrame).
///
/// Target switches are seamless: when the editor camera becomes active it
/// inherits the outgoing active camera's full pose (the preview does not
/// jump), and the gesture's yaw/pitch state re-derives from the target's
/// rotation. While the look gesture is idle the yaw/pitch FOLLOW the target,
/// so inspector/gizmo edits to the camera node are respected instead of
/// snapping back on the next look.
///
/// Flying the SCENE camera is an edit: its tab is marked unsaved (visible
/// dirty dot). No undo entry is captured for fly motion (ED-6.5 scope).
void Editor::updateFlyCamera(CameraNode* target) {
    Impl& impl = *impl_;
    if (target == nullptr)
        return;
    if (impl.editorCamera == nullptr)
        impl.editorCamera = std::make_unique<CameraNode>("editor-camera");

    // (Re-)acquisition: the editor camera inherits the outgoing view's full
    // pose (its rotation is materialized too — the idle-follow below derives
    // the gesture's yaw/pitch from the target's ACTUAL rotation, which is
    // identity until the inherited pose is written into it).
    if (impl.flyTarget != target) {
        impl.flyTarget = target;
        VLK_LOG_INFO("Editor: fly controls now drive the ACTIVE camera: '{}' ({})",
                     target->name(),
                     target == impl.editorCamera.get() ? "editor camera"
                                                       : "scene camera node");
        if (target == impl.editorCamera.get()) {
            if (const CameraNode* active = impl.renderer->activeCamera();
                active != nullptr && active != impl.editorCamera.get()) {
                TransformState pose;
                if (decomposeTransform(active->worldMatrix(), pose)) {
                    impl.editorCamera->setPosition(pose.position);
                    impl.editorCamera->setRotation(pose.rotation);
                }
            }
        }
    }

    bool moved = false;

    // Look gesture idle (whether or not the viewport is hovered): the
    // yaw/pitch state follows the target, so external edits (inspector/gizmo)
    // are the next look's starting orientation instead of being overwritten
    // by stale state.
    if (!impl.imageHovered || !ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
        TransformState pose;
        if (decomposeTransform(target->worldMatrix(), pose)) {
            const glm::vec3 forward = pose.rotation * glm::vec3(0.0f, 0.0f, -1.0f);
            impl.editorPitch = std::asin(std::clamp(forward.y, -1.0f, 1.0f));
            impl.editorYaw = std::atan2(-forward.x, -forward.z);
        }
    }

    // Controls are live while the cursor is over the preview image.
    if (impl.imageHovered) {
        const ImGuiIO& io = ImGui::GetIO();

        // Right mouse: look (yaw/pitch from the raw mouse delta).
        if (ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
            constexpr float lookSpeed = 0.0025f;
            impl.editorYaw -= static_cast<float>(io.MouseDelta.x) * lookSpeed;
            impl.editorPitch -= static_cast<float>(io.MouseDelta.y) * lookSpeed;
            impl.editorPitch = std::clamp(impl.editorPitch, -1.553f, 1.553f);
            target->setRotation(impl.editorCameraRotation());
            moved = true;

            // WASD+QE fly (forward/back, strafe, up/down in world space).
            const glm::quat rotation = impl.editorCameraRotation();
            const glm::vec3 forward = rotation * glm::vec3(0.0f, 0.0f, -1.0f);
            const glm::vec3 right = rotation * glm::vec3(1.0f, 0.0f, 0.0f);
            const float speed =
                impl.flySpeed * (ImGui::IsKeyDown(ImGuiKey_LeftShift) ? 2.0f : 1.0f);
            glm::vec3 move(0.0f);
            if (ImGui::IsKeyDown(ImGuiKey_W))
                move += forward;
            if (ImGui::IsKeyDown(ImGuiKey_S))
                move -= forward;
            if (ImGui::IsKeyDown(ImGuiKey_D))
                move += right;
            if (ImGui::IsKeyDown(ImGuiKey_A))
                move -= right;
            if (ImGui::IsKeyDown(ImGuiKey_E))
                move += glm::vec3(0.0f, 1.0f, 0.0f);
            if (ImGui::IsKeyDown(ImGuiKey_Q))
                move -= glm::vec3(0.0f, 1.0f, 0.0f);
            if (move != glm::vec3(0.0f)) {
                target->setPosition(target->local.position + move * speed * io.DeltaTime);
                moved = true;
            }
        }

        // Wheel: dolly along the view direction.
        if (io.MouseWheel != 0.0f) {
            const glm::quat rotation = impl.editorCameraRotation();
            const glm::vec3 forward = rotation * glm::vec3(0.0f, 0.0f, -1.0f);
            const float dolly = static_cast<float>(io.MouseWheel) * impl.flySpeed * 0.25f;
            target->setPosition(target->local.position + forward * dolly);
            moved = true;
        }
    }

    // Flying the scene camera is an edit: the tab shows its unsaved dot
    // (logged once per dirty transition, not per frame).
    if (moved && target != impl.editorCamera.get()) {
        if (const SceneTab* tab = SceneManager::get().activeTab(); tab && !tab->dirty)
            VLK_LOG_INFO("Editor: fly moved the scene camera — scene tab {} ('{}') "
                         "marked unsaved",
                         SceneManager::get().activeIndex(), tab->title());
        impl.markActiveTabDirty();
    }
}

/// Converts an ImGuizmo-manipulated world matrix back into the node's local
/// space: newLocal = inverse(parentWorld) * manipulatedWorld, decomposed into
/// position/rotation/scale. The setters invalidate the subtree's cached
/// world matrices, so the next frame's draws + inspector reflect the change.
void Editor::applyManipulatedWorld(TransformNode& node, const glm::mat4& manipulatedWorld) {
    glm::mat4 parentWorld(1.0f);
    if (const Node* parent = node.parent();
        parent != nullptr)
        if (const auto* transformParent = dynamic_cast<const TransformNode*>(parent))
            parentWorld = transformParent->worldMatrix();

    TransformState local;
    if (!decomposeTransform(glm::inverse(parentWorld) * manipulatedWorld, local))
        return; // degenerate (zero) scale — leave the node untouched

    node.setPosition(local.position);
    node.setRotation(local.rotation);
    node.setScale(local.scale);
}

/// The ImGuizmo edit surface: translate/rotate/scale on the selected
/// TransformNode, using the ACTIVE camera's matrices (the scene camera when
/// present and playback is off, else the editor camera — ED-6.5). The
/// manipulation runs on the node's WORLD matrix; applyManipulatedWorld()
/// converts the result back into local space. One undo snapshot is captured
/// per drag.
void Editor::drawViewportGizmo() {
    Impl& impl = *impl_;

    auto* node = dynamic_cast<TransformNode*>(impl.selected);
    const bool nodeValid = node != nullptr && isNodeInTree(impl.sceneRoot, node);
    // ED-6.5: the ACTIVE camera — whatever the binding logic bound this frame
    // (the scene camera when present and playback is off, else the editor
    // camera) — is also what rendered the preview.
    const CameraNode* camera = impl.renderer->activeCamera();
    const bool canDraw = nodeValid && camera != nullptr && impl.preview.set != VK_NULL_HANDLE &&
                         impl.imageSize.x > 0.0f && impl.imageSize.y > 0.0f;

    // A drag whose node/selection was lost mid-gesture (deleted, deselected,
    // preview gone) commits immediately; the normal drag end is detected
    // after Manipulate below.
    if (impl.gizmoDragging && (!canDraw || impl.editPendingNode != node)) {
        impl.gizmoDragging = false;
        impl.commitTransformEdit();
    }
    if (!canDraw)
        return;

    // Manipulate only while the preview is hovered — or while a drag may
    // still be live (ImGuizmo continues applying while the button is held,
    // even outside the rect, so the release is seen wherever it happens).
    // Note: ImGuizmo::IsUsing() is ID-scope-sensitive here, so the live-drag
    // check uses the editor's own bookkeeping flag instead.
    if (!impl.imageHovered && !impl.gizmoDragging)
        return;

    const float aspect = impl.previewAspect();
    const glm::mat4 view = camera->view();
    glm::mat4 projection = camera->projection(aspect);
    // ImGuizmo expects an OpenGL-convention projection (NDC y UP): its
    // worldToPos maps NDC to ImGui's y-down screen space with an internal
    // `trans.y = 1.f - trans.y` flip. The engine's CameraNode::projection is
    // pre-flipped for Vulkan (NDC y DOWN, -1 = top row) — feeding it to
    // ImGuizmo double-flips, so the gizmo lands on the vertically MIRRORED
    // position inside the image rect and its axes point the wrong way. Undo
    // the Vulkan flip at this boundary only (rendering keeps it).
    projection[1][1] *= -1.0f;

    ImGuizmo::SetOrthographic(false);
    ImGuizmo::SetDrawlist(); // current window = the Viewport panel
    ImGuizmo::SetRect(impl.imageMin.x, impl.imageMin.y, impl.imageSize.x, impl.imageSize.y);
    ImGuizmo::PushID(node);

    // The pre-drag transform must be read BEFORE the first manipulating
    // frame: Manipulate writes its first delta on drag start, so the
    // current local state at that point is exactly the untouched value.
    const TransformState beforeManipulate = captureTransform(*node);
    float snapTranslate[3] = {0.25f, 0.25f, 0.25f};
    float snapRotate[1] = {15.0f};
    float snapScale[3] = {0.25f, 0.25f, 0.25f};
    const float* snap = nullptr;
    switch (impl.gizmoOperation) {
        case ImGuizmo::TRANSLATE: snap = snapTranslate; break;
        case ImGuizmo::ROTATE:    snap = snapRotate; break;
        case ImGuizmo::SCALE:     snap = snapScale; break;
        default: break;
    }

    glm::mat4 world = node->worldMatrix();
    const bool manipulated =
        ImGuizmo::Manipulate(glm::value_ptr(view), glm::value_ptr(projection),
                             impl.gizmoOperation, ImGuizmo::WORLD, glm::value_ptr(world),
                             /*deltaMatrix=*/nullptr, impl.gizmoSnap ? snap : nullptr);
    // IsUsing() inside the PushID scope is authoritative for "the drag ended"
    // (the release frame still applies a final delta, so the commit follows
    // on the first frame with neither a manipulation nor a live gizmo).
    const bool usingNow = ImGuizmo::IsUsing();
    ImGuizmo::PopID();

    if (manipulated) {
        if (!impl.gizmoDragging)
            impl.beginTransformEdit(node, beforeManipulate);
        applyManipulatedWorld(*node, world);
        impl.gizmoDragging = true;
    }
    if (impl.gizmoDragging && !manipulated && !usingNow) {
        impl.gizmoDragging = false;
        impl.commitTransformEdit();
    }
}

// ---------------------------------------------------------------------------
// Panels — viewport picking (ED-1)
// ---------------------------------------------------------------------------

/// Click-to-select over the preview image. Gesture model: a left press inside
/// the image rect latches a pending pick; on release inside the rect, with the
/// pointer still within the drag threshold and no ImGuizmo drag having run
/// during the gesture, the pick resolves. Everything else (gizmo handles,
/// camera fly, rubber banding) is left alone.
///
/// Verification hook: with `VLK_EDITOR_PICK_DEBUG` set, the editor injects
/// synthetic clicks so sandbox runs can exercise picking without an input
/// automation tool. Value: a semicolon-separated click list — each item is
/// "u,v[,shift]" (normalized preview-image coordinates, 0..1, top-left
/// origin), "node:NAME[,shift]" (click the node's projected position),
/// "drag:NAME:du1,dv1:du2,dv2" (gizmo drag from one offset to another), or
/// "quit" (invoke the editor quit callback). Clicks fire 30 frames apart
/// starting at editor frame 90; node-mode clicks wait until the target is
/// projected safely inside the image. Inert without the env var.
void Editor::updateViewportPicking() {
    Impl& impl = *impl_;
    ImGuiIO& io = ImGui::GetIO();
    ++impl.pickDebugFrame;

    // -- Synthetic click hook (verification only; inert without the env var) ---
    if (!impl.pickDebugParsed) {
        impl.pickDebugParsed = true;
        if (const char* spec = std::getenv("VLK_EDITOR_PICK_DEBUG")) {
            // See updateViewportPicking() for the grammar.
            std::string_view rest = spec;
            bool allParsed = true;
            while (allParsed && !rest.empty()) {
                const size_t separator = rest.find(';');
                const std::string_view item = rest.substr(
                    0, separator == std::string_view::npos ? rest.size() : separator);
                rest = separator == std::string_view::npos
                    ? std::string_view{}
                    : rest.substr(separator + 1);
                if (item == "quit") {
                    // Drive the editor's quit callback (the File -> Quit path)
                    // — sandbox runs close the app gracefully through it.
                    impl.pickDebugClicks.push_back({0.5f, 0.5f, false, "quit"});
                } else if (item.rfind("node:", 0) == 0) {
                    const size_t shiftSeparator = item.find(',');
                    const std::string nodeName(item.substr(
                        5, shiftSeparator == std::string_view::npos ? item.size() - 5
                                                                    : shiftSeparator - 5));
                    const int shift = shiftSeparator == std::string_view::npos
                        ? 0
                        : (item.substr(shiftSeparator + 1) == "1" ? 1 : 0);
                    impl.pickDebugClicks.push_back({0.5f, 0.5f, shift != 0, nodeName});
                } else if (item.rfind("drag:", 0) == 0) {
                    // drag:NAME:du1,dv1:du2,dv2 — press at the node's projected
                    // position offset by (du1,dv1) (normalized image units),
                    // drag to offset (du2,dv2), release.
                    const std::string rest(item.substr(5));
                    const size_t colon = rest.find(':');
                    const std::string nodeName =
                        colon == std::string::npos ? rest : rest.substr(0, colon);
                    const std::string offsets =
                        colon == std::string::npos ? "0,0:0,0" : rest.substr(colon + 1);
                    float du1 = 0.0f, dv1 = 0.0f, du2 = 0.0f, dv2 = 0.0f;
                    if (std::sscanf(offsets.c_str(), "%f , %f : %f , %f", &du1, &dv1, &du2,
                                    &dv2) == 4)
                        impl.pickDebugClicks.push_back(
                            {0.5f, 0.5f, false, nodeName, true, du1, dv1, du2, dv2});
                    else
                        allParsed = false;
                } else {
                    float u = 0.5f, v = 0.5f;
                    int shift = 0;
                    if (const int fields = std::sscanf(std::string(item).c_str(), " %f , %f ,%d",
                                                       &u, &v, &shift);
                        fields >= 2)
                        impl.pickDebugClicks.push_back({std::clamp(u, 0.0f, 1.0f),
                                                        std::clamp(v, 0.0f, 1.0f),
                                                        shift != 0, {}});
                    else
                        allParsed = false;
                }
            }
            if (allParsed && !impl.pickDebugClicks.empty()) {
                for (size_t index = 0; index < impl.pickDebugClicks.size(); ++index) {
                    const Impl::PickDebugClick& click = impl.pickDebugClicks[index];
                    std::string description = click.node == "quit"
                        ? " (quit action)"
                        : std::format(" at image ({:.3f}, {:.3f})", click.u, click.v);
                    if (!click.node.empty() && click.node != "quit")
                        description = click.drag
                            ? std::format(" dragging node '{}' from ({:.3f}, {:.3f}) to "
                                          "({:.3f}, {:.3f})",
                                          click.node, click.du1, click.dv1, click.du2, click.dv2)
                            : std::format(" on node '{}'", click.node);
                    VLK_LOG_INFO("Editor: pick-debug click {} armed{}{}", index, description,
                                 click.shift ? " +Shift" : "");
                }
            } else {
                VLK_LOG_WARN("Editor: VLK_EDITOR_PICK_DEBUG='{}' not understood "
                             "(expected 'u,v[,shift]' or 'node:NAME[,shift]', "
                             "semicolon-separated)",
                             spec);
                impl.pickDebugClicks.clear();
            }
        }
    }
    if (!impl.pickDebugClicks.empty() && impl.imageSize.x > 0.0f && impl.imageSize.y > 0.0f) {
        constexpr uint64_t kFirstPressFrame = 90; // scene camera + physics settled
        constexpr uint64_t kSpacing = 30;         // minimum frames between clicks
        constexpr uint64_t kHoldFrames = 2;       // press .. release (min gesture)
        const uint64_t frame = impl.pickDebugFrame;
        for (size_t index = 0; index < impl.pickDebugClicks.size(); ++index) {
            Impl::PickDebugClick& click = impl.pickDebugClicks[index];
            // A click starts when its turn comes AND (node mode) its target's
            // projected position is inside the image (a falling node waits
            // until it is hoverable).
            if (click.startFrame == 0) {
                if (frame < kFirstPressFrame)
                    continue;
                // Wait for the previous click to actually START (a node-mode
                // click may wait arbitrarily long for its target).
                if (index > 0 && (impl.pickDebugClicks[index - 1].startFrame == 0 ||
                                  frame < impl.pickDebugClicks[index - 1].startFrame +
                                  kHoldFrames + kSpacing))
                    continue;
                if (click.node == "quit") {
                    click.startFrame = frame;
                    VLK_LOG_INFO("Editor: pick-debug quit");
                    if (impl.quitCallback)
                        impl.quitCallback();
                    continue;
                }
                if (!click.node.empty()) {
                    // Project the node's world position with the same view/
                    // projection the preview was rendered with, then map the
                    // NDC into the letterbox rect — the click lands exactly
                    // on the object's projected pixel if (and only if) the
                    // whole rect -> NDC -> ray round trip is consistent.
                    Node* target = impl.sceneRoot != nullptr
                        ? impl.sceneRoot->findChild(click.node, /*recursive=*/true)
                        : nullptr;
                    auto* transform = dynamic_cast<TransformNode*>(target);
                    const CameraNode* camera = impl.renderer->activeCamera();
                    if (transform == nullptr || camera == nullptr)
                        continue; // node/camera not ready yet — try next frame
                    const glm::vec4 clip = camera->projection(impl.previewAspect()) *
                                           camera->view() *
                                           glm::vec4(transform->worldPosition(), 1.0f);
                    if (clip.w <= 0.0f)
                        continue; // behind the camera
                    const glm::vec2 ndc{clip.x / clip.w, clip.y / clip.w};
                    click.u = (ndc.x + 1.0f) * 0.5f;
                    click.v = (ndc.y + 1.0f) * 0.5f;
                    if (click.u < 0.15f || click.u > 0.85f || click.v < 0.15f ||
                        click.v > 0.85f)
                        continue; // not safely hoverable yet — wait
                }
                click.startFrame = frame;
            }

            // Injections are consumed by the NEXT frame's NewFrame: button
            // down for kHoldFrames from the start frame (drag positions
            // interpolate toward the release offset), then the release.
            const uint64_t press = click.startFrame;
            if (frame > press + kHoldFrames)
                continue;
            float u = click.u, v = click.v;
            if (click.drag) {
                const float t = frame <= press
                    ? 0.0f
                    : std::min(1.0f, static_cast<float>(frame - press) /
                                         static_cast<float>(kHoldFrames - 1));
                u += click.du1 + (click.du2 - click.du1) * t;
                v += click.dv1 + (click.dv2 - click.dv1) * t;
            }
            const ImVec2 pos{impl.imageMin.x + u * impl.imageSize.x,
                             impl.imageMin.y + v * impl.imageSize.y};
            io.AddMousePosEvent(pos.x, pos.y);
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, frame < press + kHoldFrames);
            // io.KeyShift derives from the ImGuiMod_Shift slot (see
            // GetMergedModsFromKeys), which the GLFW backend re-asserts from
            // real hardware state on every key/mouse callback — inject the
            // mod alias (and the physical key for IsKeyDown consumers).
            io.AddKeyEvent(ImGuiKey_LeftShift, click.shift);
            io.AddKeyEvent(ImGuiMod_Shift, click.shift);
            break;
        }
    }

    // -- Click gesture tracking ----------------------------------------------------
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && impl.imageHovered &&
        !ImGuizmo::IsUsing()) {
        impl.pickPressActive = true;
        impl.pickSuppressByGizmo = false;
        impl.pickPressPos = io.MousePos;
    }
    if (!impl.pickPressActive)
        return;

    // A gizmo drag ran during the gesture: the press landed on a gizmo
    // handle — that interaction belongs to the manipulation, never a pick.
    if (ImGuizmo::IsUsing())
        impl.pickSuppressByGizmo = true;

    const float offsetX = io.MousePos.x - impl.pickPressPos.x;
    const float offsetY = io.MousePos.y - impl.pickPressPos.y;
    const bool dragged = offsetX * offsetX + offsetY * offsetY >
                         kPickDragThresholdPx * kPickDragThresholdPx;
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (!impl.pickSuppressByGizmo && !dragged && impl.imageHovered) {
            const float clickPos[2] = {io.MousePos.x, io.MousePos.y};
            resolveViewportPick(clickPos, io.KeyShift);
        }
        impl.pickPressActive = false;
    } else if (dragged) {
        impl.pickPressActive = false; // became a drag (fly look / gizmo / band)
    }
}

/// Resolves a click through the letterbox rect -> NDC -> world ray (the SAME
/// camera view/projection the preview was rendered with) -> selection. Both
/// resolution paths run and the CLOSEST hit wins: a mesh without a physics
/// body can stand in front of (or behind) a body, so a fixed priority would
/// pick occluded nodes.
void Editor::resolveViewportPick(const float screenPos[2], bool keepOnMiss) {
    Impl& impl = *impl_;
    if (impl.imageSize.x <= 0.0f || impl.imageSize.y <= 0.0f)
        return;
    // The same camera whose view/projection rendered the preview (ED-6.5:
    // the active camera — scene camera when present and playback is off).
    const CameraNode* camera = impl.renderer->activeCamera();
    if (camera == nullptr)
        return;

    // Window pixels -> preview-image-relative -> the projection's NDC. The
    // preview renders with the camera's Vulkan-convention projection (NDC
    // y = -1 at the TOP row), so the vertical mapping is direct.
    const float u = (screenPos[0] - impl.imageMin.x) / impl.imageSize.x;
    const float v = (screenPos[1] - impl.imageMin.y) / impl.imageSize.y;
    const glm::vec2 ndc{u * 2.0f - 1.0f, v * 2.0f - 1.0f};
    const PickRay ray = viewportRayFromNdc(ndc, camera->view(),
                                           camera->projection(impl.previewAspect()));

    // 1) Physics raycast: first body along the ray -> the RigidBodyNode in
    //    the scene tree whose body matches the hit.
    Node* hitNode = nullptr;
    float hitDistance = FLT_MAX; // from the ray origin (near plane), meters
    glm::vec3 hitPosition{0.0f};
    const char* hitSource = "physics raycast";
    const float rayLength =
        camera->farPlane > camera->nearPlane ? camera->farPlane : kPickRayLength;
    if (PhysicsWorld* physics = PhysicsWorld::get();
        physics != nullptr && physics->isInitialized()) {
        const glm::vec3 to = ray.origin + ray.direction * rayLength;
        if (const std::optional<PhysicsWorld::RayHit> hit = physics->raycast(ray.origin, to)) {
            if (Node* bodyNode = findBodyNode(impl.sceneRoot, hit->bodyId);
                bodyNode != nullptr) {
                hitNode = bodyNode;
                hitDistance = hit->fraction * rayLength;
                hitPosition = hit->position;
            } else {
                VLK_LOG_INFO("Editor: physics hit body {} has no node in the scene tree",
                             hit->bodyId);
            }
        }
    }

    // 2) CPU triangle picking over MeshNodes (covers nodes without physics
    //    bodies). The closer of the two hits wins.
    MeshPickResult best;
    pickMeshTriangles(impl.sceneRoot, ray, impl.pickMeshCache, best);
    if (best.node != nullptr && best.distance < hitDistance) {
        hitNode = best.node;
        hitDistance = best.distance;
        hitPosition = best.position;
        hitSource = "mesh raycast";
    }

    if (hitNode != nullptr) {
        // ED-6.1: a hit on a body's MESH CHILD selects the body node — the
        // visual belongs to the physics node (the crate's box body and its
        // crate-mesh child are coincident, and moving the mesh child with a
        // gizmo would detach the visual from the collider). Pure mesh nodes
        // (no body ancestor) keep their own selection.
        for (Node* ancestor = hitNode->parent(); ancestor != nullptr;
             ancestor = ancestor->parent()) {
            if (dynamic_cast<RigidBodyNode*>(ancestor) != nullptr) {
                hitNode = ancestor;
                break;
            }
        }
        impl.selected = hitNode; // hierarchy + inspector read `selected`
        VLK_LOG_INFO("Editor: picked '{}' ({}, distance {:.2f}, hit at {:.2f} {:.2f} {:.2f})",
                     hitNode->name(), hitSource, hitDistance, hitPosition.x, hitPosition.y,
                     hitPosition.z);
        return;
    }

    // 3) Miss: a plain click clears the selection, Shift+click keeps it
    //    (documented in the Viewport panel hint).
    if (keepOnMiss) {
        VLK_LOG_INFO("Editor: picked nothing — selection kept ({})",
                     impl.selected != nullptr ? impl.selected->name() : std::string("none"));
        return;
    }
    if (impl.selected != nullptr)
        VLK_LOG_INFO("Editor: picked nothing — selection cleared");
    impl.selected = nullptr;
}

/// Verification hook for the ED-2 transport: with VLK_EDITOR_PLAY_DEBUG set,
/// the editor drives play/pause/stop + position logging on a fixed script —
/// sandbox runs can prove the snapshot semantics without input automation.
/// Value: semicolon-separated steps, run in order —
///     "play"      Editor::play() (start or resume)
///     "pause"     Editor::pause()
///     "stop"      Editor::stop() (queued; applied at the frame boundary)
///     "wait:N"    gate the following steps for N editor frames
///     "pos:NAME"  log the named node's world position (recursive lookup)
///     "flyw:N"    hold the fly gesture (RMB + W, cursor over the preview
///                 center) for N editor frames — moves the ACTIVE camera
///                 (ED-6.5)
///     "camlog:N"  log both view bindings per frame for N editor frames
///                 (ED-8: editor view = preview camera, game view = session
///                 camera)
///     "quit"      invoke the editor quit callback (graceful shutdown path)
/// Example: "wait:120;pos:crate;play;wait:90;pause;stop;quit".
/// Inert without the env var (sibling of VLK_EDITOR_PICK_DEBUG).
void Editor::updatePlayDebugHook() {
    Impl& impl = *impl_;
    const uint64_t frame = ++impl.playDebugFrame;

    if (!impl.playDebugParsed) {
        impl.playDebugParsed = true;
        if (const char* spec = std::getenv("VLK_EDITOR_PLAY_DEBUG")) {
            std::string_view rest = spec;
            bool allParsed = true;
            while (allParsed && !rest.empty()) {
                const size_t separator = rest.find(';');
                const std::string_view item = rest.substr(
                    0, separator == std::string_view::npos ? rest.size() : separator);
                rest = separator == std::string_view::npos
                    ? std::string_view{}
                    : rest.substr(separator + 1);
                if (item == "play" || item == "pause" || item == "stop" || item == "quit") {
                    Impl::PlayDebugStep step;
                    step.kind = item == "play"   ? Impl::PlayDebugStep::Kind::Play
                              : item == "pause"  ? Impl::PlayDebugStep::Kind::Pause
                              : item == "stop"   ? Impl::PlayDebugStep::Kind::Stop
                                                 : Impl::PlayDebugStep::Kind::Quit;
                    impl.playDebugSteps.push_back(std::move(step));
                } else if (item.rfind("wait:", 0) == 0) {
                    Impl::PlayDebugStep step;
                    step.kind = Impl::PlayDebugStep::Kind::Wait;
                    step.frames = std::strtoull(std::string(item.substr(5)).c_str(),
                                                nullptr, 10);
                    impl.playDebugSteps.push_back(std::move(step));
                } else if (item.rfind("pos:", 0) == 0) {
                    Impl::PlayDebugStep step;
                    step.kind = Impl::PlayDebugStep::Kind::Position;
                    step.node = std::string(item.substr(4));
                    impl.playDebugSteps.push_back(std::move(step));
                } else if (item.rfind("flyw:", 0) == 0) {
                    // ED-6.5: hold the fly gesture (RMB + W, cursor over the
                    // preview center) for N editor frames — moves the ACTIVE
                    // camera without input automation.
                    Impl::PlayDebugStep step;
                    step.kind = Impl::PlayDebugStep::Kind::Fly;
                    step.frames = std::strtoull(std::string(item.substr(5)).c_str(),
                                                nullptr, 10);
                    impl.playDebugSteps.push_back(std::move(step));
                } else if (item.rfind("camlog:", 0) == 0) {
                    // ED-8: log both view bindings per frame for N editor
                    // frames (the sandbox verification reads these lines).
                    Impl::PlayDebugStep step;
                    step.kind = Impl::PlayDebugStep::Kind::CamLog;
                    step.frames = std::strtoull(std::string(item.substr(7)).c_str(),
                                                nullptr, 10);
                    impl.playDebugSteps.push_back(std::move(step));
                } else {
                    allParsed = false;
                }
            }
            if (allParsed && !impl.playDebugSteps.empty()) {
                VLK_LOG_INFO("Editor: play-debug script armed ({} steps)", impl.playDebugSteps.size());
            } else {
                VLK_LOG_WARN("Editor: VLK_EDITOR_PLAY_DEBUG='{}' not understood (expected "
                             "'play'/'pause'/'stop'/'wait:N'/'pos:NAME'/'flyw:N'/'camlog:N'/'quit', "
                             "semicolon-separated)",
                             spec);
                impl.playDebugSteps.clear();
            }
        }
    }

    while (impl.playDebugCursor < impl.playDebugSteps.size() &&
           frame >= impl.playDebugDueFrame) {
        const Impl::PlayDebugStep& step = impl.playDebugSteps[impl.playDebugCursor];
        switch (step.kind) {
            case Impl::PlayDebugStep::Kind::Wait:
                impl.playDebugDueFrame = frame + step.frames;
                break;
            case Impl::PlayDebugStep::Kind::Play:
                VLK_LOG_INFO("Editor: play-debug -> play");
                play();
                break;
            case Impl::PlayDebugStep::Kind::Pause:
                VLK_LOG_INFO("Editor: play-debug -> pause");
                pause();
                break;
            case Impl::PlayDebugStep::Kind::Stop:
                VLK_LOG_INFO("Editor: play-debug -> stop");
                stop();
                break;
            case Impl::PlayDebugStep::Kind::Position: {
                Node* target = impl.sceneRoot != nullptr
                    ? impl.sceneRoot->findChild(step.node, /*recursive=*/true)
                    : nullptr;
                if (auto* transform = dynamic_cast<TransformNode*>(target)) {
                    const glm::vec3 position = transform->worldPosition();
                    VLK_LOG_INFO("Editor: play-debug pos '{}' = ({:.4f}, {:.4f}, {:.4f})",
                                 step.node, position.x, position.y, position.z);
                } else {
                    VLK_LOG_WARN("Editor: play-debug pos '{}': node not found "
                                 "(or has no transform)",
                                 step.node);
                }
                break;
            }
            case Impl::PlayDebugStep::Kind::Fly:
                VLK_LOG_INFO("Editor: play-debug -> fly gesture for {} frames "
                             "(RMB + W over the preview center — moves the ACTIVE "
                             "camera)",
                             step.frames);
                impl.flyInjectLeft = static_cast<int64_t>(step.frames);
                break;
            case Impl::PlayDebugStep::Kind::CamLog:
                VLK_LOG_INFO("Editor: play-debug -> logging both view bindings for {} "
                             "frames",
                             step.frames);
                impl.camLogFrames = step.frames;
                break;
            case Impl::PlayDebugStep::Kind::Quit:
                VLK_LOG_INFO("Editor: play-debug quit");
                if (impl.quitCallback)
                    impl.quitCallback();
                else
                    VLK_LOG_WARN("Editor: play-debug quit without a quit callback");
                break;
        }
        ++impl.playDebugCursor;
    }

    // Synthetic fly input (flyw:N): queued before NewFrame each frame, so the
    // gesture is live for it — cursor over the preview center (last frame's
    // recorded image rect) + RMB + W. The final frame releases the controls.
    if (impl.flyInjectLeft > 0) {
        --impl.flyInjectLeft;
        ImGuiIO& io = ImGui::GetIO();
        if (impl.flyInjectLeft > 0 && impl.imageSize.x > 0.0f) {
            const ImVec2 center{impl.imageMin.x + impl.imageSize.x * 0.5f,
                                impl.imageMin.y + impl.imageSize.y * 0.5f};
            io.AddMousePosEvent(center.x, center.y);
            io.AddMouseButtonEvent(ImGuiMouseButton_Right, true);
            io.AddKeyEvent(ImGuiKey_W, true);
        } else {
            io.AddMouseButtonEvent(ImGuiMouseButton_Right, false);
            io.AddKeyEvent(ImGuiKey_W, false);
        }
    }
}

/// Verification hook for ED-3 scene tabs (sibling of the play hook): with
/// VLK_EDITOR_TAB_DEBUG set, the editor drives tab operations on a fixed
/// script — sandbox runs can prove the tab model without input automation.
/// Value: semicolon-separated steps, run in order —
///     "create[:NAME]"  createScene() — in-memory untitled tab; a
///                      CameraNode named "camera" plus a marker child are
///                      added (debug-only) so the app's per-frame camera
///                      re-bind and the position log have a target
///     "open:PATH"      openScene() with an ASSET-RELATIVE scene path
///     "activate:N"     activateTab(N) — the real queued switch path
///     "clicktab:N"     synthesize a TOP TAB BAR click on scene tab N
///                      (ED-7: scenes only — script tabs live in the
///                      Viewport's inner tab group; select those with the
///                      browser hook's scripttab:N) — the same
///                      handleTabBarClick path a real left-click resolves
///                      (ED-6.4)
///     "close:N"        requestCloseTab(N) — a dirty tab opens the prompt
///     "answer:save|dont|cancel"  resolve the pending unsaved prompt
///     "markdirty"      markDirty(activeIndex()) (simulates an edit)
///     "tabs"           log every tab (index, id, title, dirty, tree state)
///     "pos:NAME"       log the named node's world position (active tree)
///     "wait:N"         gate the following steps for N editor frames
///     "quit"           invoke the editor quit callback (graceful shutdown)
/// Example: "tabs;create:second-scene;wait:30;activate:1;wait:30;tabs;
/// markdirty;wait:5;tabs;activate:0;wait:30;pos:tab-marker;quit".
/// Inert without the env var.
void Editor::updateTabDebugHook() {
    Impl& impl = *impl_;
    const uint64_t frame = ++impl.tabDebugFrame;

    if (!impl.tabDebugParsed) {
        impl.tabDebugParsed = true;
        if (const char* spec = std::getenv("VLK_EDITOR_TAB_DEBUG")) {
            std::string_view rest = spec;
            bool allParsed = true;
            while (allParsed && !rest.empty()) {
                const size_t separator = rest.find(';');
                const std::string_view item = rest.substr(
                    0, separator == std::string_view::npos ? rest.size() : separator);
                rest = separator == std::string_view::npos
                    ? std::string_view{}
                    : rest.substr(separator + 1);
                auto push = [&](Impl::TabDebugStep::Kind kind, std::string text = {},
                                int64_t index = 0) {
                    Impl::TabDebugStep step;
                    step.kind = kind;
                    step.text = std::move(text);
                    step.index = index;
                    impl.tabDebugSteps.push_back(std::move(step));
                };
                if (item == "quit") {
                    push(Impl::TabDebugStep::Kind::Quit);
                } else if (item == "markdirty") {
                    push(Impl::TabDebugStep::Kind::MarkDirty);
                } else if (item == "tabs") {
                    push(Impl::TabDebugStep::Kind::Tabs);
                } else if (item == "tree") {
                    // ED-6.1: dump the ACTIVE tab's tree (the hierarchy's
                    // content) — migrated demo nodes are visible here.
                    push(Impl::TabDebugStep::Kind::Tree);
                } else if (item.rfind("create", 0) == 0 &&
                           (item.size() == 6 || item[6] == ':')) {
                    push(Impl::TabDebugStep::Kind::Create,
                         item.size() > 7 ? std::string(item.substr(7)) : "second-scene");
                } else if (item.rfind("open:", 0) == 0) {
                    push(Impl::TabDebugStep::Kind::Open, std::string(item.substr(5)));
                } else if (item.rfind("activate:", 0) == 0) {
                    push(Impl::TabDebugStep::Kind::Activate, {},
                         std::atoll(std::string(item.substr(9)).c_str()));
                } else if (item.rfind("clicktab:", 0) == 0) {
                    // ED-6.4: synthesize a TOP TAB BAR click on scene tab N
                    // (ED-7: scenes only) — the same handleTabBarClick path
                    // a real left-click resolves.
                    push(Impl::TabDebugStep::Kind::ClickTab, {},
                         std::atoll(std::string(item.substr(9)).c_str()));
                } else if (item.rfind("close:", 0) == 0) {
                    push(Impl::TabDebugStep::Kind::Close, {},
                         std::atoll(std::string(item.substr(6)).c_str()));
                } else if (item.rfind("answer:", 0) == 0) {
                    const std::string verb = std::string(item.substr(7));
                    const int64_t choice = verb == "save"  ? 0
                        : verb == "dont"                  ? 1
                                                          : 2;
                    push(Impl::TabDebugStep::Kind::Answer, verb, choice);
                } else if (item.rfind("wait:", 0) == 0) {
                    Impl::TabDebugStep step;
                    step.kind = Impl::TabDebugStep::Kind::Wait;
                    step.frames = std::strtoull(std::string(item.substr(5)).c_str(),
                                                nullptr, 10);
                    impl.tabDebugSteps.push_back(std::move(step));
                } else if (item.rfind("pos:", 0) == 0) {
                    push(Impl::TabDebugStep::Kind::Position, std::string(item.substr(4)));
                } else {
                    allParsed = false;
                }
            }
            if (allParsed && !impl.tabDebugSteps.empty()) {
                impl.tabDebugArmed = true;
                VLK_LOG_INFO("Editor: tab-debug script armed ({} steps)",
                             impl.tabDebugSteps.size());
            } else {
                VLK_LOG_WARN("Editor: VLK_EDITOR_TAB_DEBUG='{}' not understood (expected "
                             "'create[:NAME]'/'open:PATH'/'activate:N'/'close:N'/"
                             "'clicktab:N'/'answer:save|dont|cancel'/'markdirty'/'tabs'/"
                             "'tree'/'pos:NAME'/'wait:N'/'quit', semicolon-separated)",
                             spec);
                impl.tabDebugSteps.clear();
            }
        }
    }

    SceneManager& scenes = SceneManager::get();
    while (impl.tabDebugCursor < impl.tabDebugSteps.size() &&
           frame >= impl.tabDebugDueFrame) {
        const Impl::TabDebugStep& step = impl.tabDebugSteps[impl.tabDebugCursor];
        switch (step.kind) {
            case Impl::TabDebugStep::Kind::Wait:
                impl.tabDebugDueFrame = frame + step.frames;
                break;
            case Impl::TabDebugStep::Kind::Create: {
                const int index = scenes.createScene("TransformNode", step.text);
                VLK_LOG_INFO("Editor: tab-debug create '{}' -> tab {}", step.text, index);
                if (index >= 0 && scenes.tab(index)) {
                    // Debug-only dressing: a camera (the app re-binds
                    // "camera" per frame — proves the re-bind per tab) and a
                    // distinctly-positioned marker (pos: evidence).
                    Node* root = scenes.tab(index)->root.get();
                    if (root->findChild("camera", true) == nullptr) {
                        auto camera = std::make_shared<CameraNode>("camera");
                        camera->setPosition({4.0f, 3.0f, 8.0f});
                        root->addChild(camera);
                    }
                    auto marker = std::make_shared<TransformNode>("tab-marker");
                    marker->setPosition({2.0f, 1.0f, 0.0f});
                    root->addChild(marker);
                }
                break;
            }
            case Impl::TabDebugStep::Kind::Open: {
                const std::filesystem::path path = fs::Paths::assetPath(step.text);
                const int index = scenes.openScene(path);
                VLK_LOG_INFO("Editor: tab-debug open '{}' -> tab {}", step.text, index);
                break;
            }
            case Impl::TabDebugStep::Kind::Activate:
                VLK_LOG_INFO("Editor: tab-debug -> activate tab {}", step.index);
                activateTab(static_cast<int>(step.index));
                break;
            case Impl::TabDebugStep::Kind::ClickTab:
                VLK_LOG_INFO("Editor: tab-debug -> click tab {} (synthetic tab-bar click)",
                             step.index);
                handleTabBarClick(static_cast<int>(step.index));
                break;
            case Impl::TabDebugStep::Kind::Close:
                VLK_LOG_INFO("Editor: tab-debug -> close tab {}", step.index);
                requestCloseTab(static_cast<int>(step.index));
                break;
            case Impl::TabDebugStep::Kind::Answer:
                VLK_LOG_INFO("Editor: tab-debug -> answer '{}'", step.text);
                resolveClosePrompt(static_cast<int>(step.index));
                break;
            case Impl::TabDebugStep::Kind::MarkDirty:
                VLK_LOG_INFO("Editor: tab-debug -> mark tab dirty (active index {})",
                             scenes.activeIndex());
                scenes.markDirty(scenes.activeIndex());
                break;
            case Impl::TabDebugStep::Kind::Tabs:
                VLK_LOG_INFO("Editor: tab-debug tab list ({} open, active {}):",
                             scenes.tabCount(), scenes.activeIndex());
                for (int index = 0; index < scenes.tabCount(); ++index) {
                    const SceneTab* tab = scenes.tab(index);
                    VLK_LOG_INFO("Editor: tab-debug   tab {}: id={} title='{}' dirty={} "
                                 "tree={}",
                                 index, tab->id, tab->title(), tab->dirty,
                                 tab->root ? std::format("attached root '{}' ({} nodes)",
                                                         tab->root->name(),
                                                         countNodes(tab->root.get()))
                                           : std::string("suspended (serialized state)"));
                }
                break;
            case Impl::TabDebugStep::Kind::Tree: {
                // Depth-first dump of the attached tree (name + type) — the
                // hierarchy panel's content.
                Node* tree = scenes.currentScene();
                if (tree == nullptr) {
                    VLK_LOG_WARN("Editor: tab-debug tree: no active scene");
                    break;
                }
                VLK_LOG_INFO("Editor: tab-debug tree of '{}' (active tab {}):",
                             tree->name(), scenes.activeIndex());
                const std::function<void(Node*, int)> dump = [&](Node* node, int depth) {
                    VLK_LOG_INFO("Editor: tab-debug   {}{} ('{}')",
                                 std::string(static_cast<size_t>(depth) * 2, ' '),
                                 node->vlkTypeName(), node->name());
                    for (const auto& child : node->children())
                        dump(child.get(), depth + 1);
                };
                dump(tree, 0);
                break;
            }
            case Impl::TabDebugStep::Kind::Position: {
                Node* target = impl.sceneRoot != nullptr
                    ? impl.sceneRoot->findChild(step.text, /*recursive=*/true)
                    : nullptr;
                if (auto* transform = dynamic_cast<TransformNode*>(target)) {
                    const glm::vec3 position = transform->worldPosition();
                    VLK_LOG_INFO("Editor: tab-debug pos '{}' = ({:.4f}, {:.4f}, {:.4f}) "
                                 "(active tab {})",
                                 step.text, position.x, position.y, position.z,
                                 scenes.activeIndex());
                } else {
                    VLK_LOG_WARN("Editor: tab-debug pos '{}': node not found in the "
                                 "attached tree (active tab {})",
                                 step.text, scenes.activeIndex());
                }
                break;
            }
            case Impl::TabDebugStep::Kind::Quit:
                VLK_LOG_INFO("Editor: tab-debug quit");
                if (impl.quitCallback)
                    impl.quitCallback();
                else
                    VLK_LOG_WARN("Editor: tab-debug quit without a quit callback");
                break;
        }
        ++impl.tabDebugCursor;
    }
}

// ---------------------------------------------------------------------------
// Panels — asset browser + script tabs (ED-4)
// ---------------------------------------------------------------------------

/// Lazily points the browser at the app's asset directory (first use; the
/// application initializes Paths before the editor renders).
void Editor::ensureBrowserRoot() {
    Impl& impl = *impl_;
    if (impl.browserRooted)
        return;
    impl.browserRooted = true;
    const std::filesystem::path root = fs::Paths::base() / "assets";
    impl.browser.setRoot(root);
    VLK_LOG_INFO("Editor: asset browser rooted at '{}'", root.string());
}

/// File > Open Project... (ED-6.3): no native file dialog — the Assets panel
/// IS the picker. Raises + focuses the panel (a docked-away/collapsed panel
/// made the old in-place filter change look like "nothing happened"), then
/// pre-filters on ".vproj" (a double-click opens; the .vproj row action maps
/// to OpenProject). The focus change is deferred to the host-window scope
/// (pendingBrowserFocus) so it survives the menu popup stack.
void Editor::openProjectPicker() {
    Impl& impl = *impl_;
    impl.showBrowser = true;
    ensureBrowserRoot();
    impl.browser.setFilter(".vproj");
    std::snprintf(impl.browserFilter, sizeof(impl.browserFilter), "%s",
                  impl.browser.filter().c_str());
    impl.pendingBrowserFocus = true;
    VLK_LOG_INFO("Editor: Assets panel raised + focused as the project picker "
                 "(filtered on '.vproj') — double-click a .vproj to open it");
}

void Editor::openBrowserEntry(const BrowserRow& row) {
    Impl& impl = *impl_;
    if (row.isDirectory)
        return;
    const AssetBrowser::FileAction action = AssetBrowser::actionFor(row.path);
    switch (action) {
        case AssetBrowser::FileAction::OpenScene: {
            SceneManager& scenes = SceneManager::get();
            const int index = scenes.openScene(row.path);
            if (index >= 0) {
                VLK_LOG_INFO("Editor: browser opened scene '{}' as tab {}", row.relPath,
                             index);
                activateTab(index); // queued to the frame boundary (ED-3 model)
            } else {
                VLK_LOG_ERROR("Editor: browser could not open scene '{}'", row.relPath);
            }
            break;
        }
        case AssetBrowser::FileAction::EditScript:
            openScriptTab(row.path);
            break;
        case AssetBrowser::FileAction::PreviewTexture:
            // Opened in the host window's scope by drawTexturePreview() (the
            // "Save Scene As" pattern — popup scope must match).
            impl.pendingTexturePreviewPath = row.relPath;
            break;
        case AssetBrowser::FileAction::MeshInfo:
            impl.pendingMeshInfoPath = row.relPath;
            break;
        case AssetBrowser::FileAction::OpenProject:
            // ED-5: the browser is the Open Project picker (File > Open
            // Project... pre-filters the panel on ".vproj"). The request
            // prompts over unsaved tabs itself.
            requestOpenProject(row.path);
            break;
        case AssetBrowser::FileAction::None:
            VLK_LOG_INFO("Editor: browser: no action for '{}'", row.relPath);
            break;
    }
}

void Editor::drawBrowserPanel() {
    Impl& impl = *impl_;
    if (!impl.showBrowser)
        return;
    ensureBrowserRoot();

    ImGui::SetNextWindowSize(ImVec2(280.0f, 260.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin("Assets");

    // Filter box + Refresh button (ED-9: the refresh-icon button in the same
    // 72px slot while the icon set is loaded; the text button otherwise).
    const IconCache::Resolved refreshIcon = ensureIcon("refresh");
    const float refreshWidth = 72.0f;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - refreshWidth -
                            ImGui::GetStyle().ItemSpacing.x);
    if (ImGui::InputText("##filter", impl.browserFilter, sizeof(impl.browserFilter)))
        impl.browser.setFilter(impl.browserFilter);
    ImGui::SameLine();
    const IconButtonResult refresh =
        iconButton("##refreshAssets", refreshIcon, "Rescan the asset tree", refreshWidth);
    if (refresh.drawn ? refresh.clicked
                      : ImGui::Button("Refresh", ImVec2(refreshWidth, 0.0f)))
        impl.browser.refresh();

    // Auto-refresh (2 Hz mtime poll): the LISTING follows the directory
    // state (names/sizes/rows); no asset hot-reload promises.
    impl.browser.tick(ImGui::GetIO().DeltaTime);

    if (ImGui::BeginChild("##rows", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None)) {
        const std::vector<BrowserRow>& rows = impl.browser.rows();
        if (rows.empty()) {
            if (impl.browser.filter().empty())
                ImGui::TextDisabled("No assets under the browser root");
            else
                ImGui::TextDisabled("No matches for '%s'", impl.browser.filter().c_str());
        }
        // Size column right edge, content-aware: the window width includes a
        // vertical scrollbar (GetContentRegionAvail does not), so the sizes
        // stay clear of it. Rows span the full width and the size Text is an
        // id=0 item (no ButtonBehavior — it never claims hover), so clicks,
        // double-clicks and the expand arrows work over the size area too
        // (verified against this vendored ImGui's hover resolution: the
        // interaction checks below run while LastItemData is still the row).
        const float sizeColumnX = ImGui::GetCursorPosX() +
                                  ImGui::GetContentRegionAvail().x - 76.0f;

        // -- Flat pre-order tree rendering (ED-6.3 fix) ------------------------
        // rows() is a FLAT depth-first list, so the loop owns the tree
        // structure explicitly. openFolderDepth is the depth of the folder
        // whose TreePush is active RIGHT NOW: the push must stay active while
        // the following deeper rows (its descendants) draw, or they render
        // un-indented under the wrong ID stack. collapseDepth is the depth of
        // the most recent COLLAPSED folder: deeper rows are hidden until a
        // row at depth <= collapseDepth ends its subtree (drawn folders never
        // nest inside a collapsed one, so one int tracks the constraint).
        // Folders toggle on a SINGLE click anywhere in the row (VS Code-style
        // select+toggle — no OpenOnArrow gate); files open on double-click /
        // Enter, as before.
        int openFolderDepth = -1;
        int collapseDepth = INT_MAX;
        size_t visibleRowCount = 0;
        std::vector<const BrowserRow*> visibleRows; // verification dump
        for (const BrowserRow& row : rows) {
            if (row.depth > collapseDepth)
                continue; // inside a collapsed folder: not drawn at all
            collapseDepth = INT_MAX; // this visible row ends that constraint
            visibleRows.push_back(&row);
            while (openFolderDepth >= row.depth) {
                ImGui::TreePop(); // the enclosing open subtree ended here
                --openFolderDepth;
            }

            ImGui::PushID(row.relPath.c_str());
            ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanFullWidth;
            if (row.isDirectory) {
                flags |= ImGuiTreeNodeFlags_DefaultOpen; // small trees: expanded
            } else {
                flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
            }
            // The last-clicked row (Enter opens it) is highlighted.
            if (impl.browserSelectedRow == row.relPath)
                flags |= ImGuiTreeNodeFlags_Selected;
            // The row's ID must be captured BEFORE TreeNodeEx pushes (the
            // pending-toggle write below targets the exact storage key).
            const ImGuiID rowId = ImGui::GetID("##row");
            // ED-9: the row icon — folder vs folder_open (the folder's stored
            // open state BEFORE this click's toggle; the same storage the
            // verification hook writes), else the extension-mapped file icon.
            // The probe wraps the texture on first availability.
            const std::string iconName = row.isDirectory
                ? std::string(ImGui::GetStateStorage()->GetInt(rowId, 1) != 0
                                  ? "folder_open"
                                  : "folder")
                : IconCache::fileIconFor(row.path.extension().string());
            const IconCache::Resolved rowIcon = ensureIcon(iconName.c_str());
            const bool iconReady =
                rowIcon.state == IconCache::State::Ready && rowIcon.descriptorSet != nullptr;
            const std::string label =
                std::format("{} {}", IconCache::fallbackGlyph(iconName), row.name);
            const bool opened = ImGui::TreeNodeEx("##row", flags, "%s",
                                                  iconReady ? "" : label.c_str());
            ++visibleRowCount;

            // Click selects (Enter opens the selection); folders toggle here
            // too (the TreeNode's own click handling flips its open state);
            // double-click opens files.
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
                impl.browserSelectedRow = row.relPath;
            if (!row.isDirectory && ImGui::IsItemHovered() &&
                ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                openBrowserEntry(row);

            // ED-9: the icon form's name — the TreeNode's label is empty
            // there, so the row's text draws after the image (the fallback
            // keeps the "[D]/[F] <name>" label form above).
            if (iconReady) {
                ImGui::SameLine();
                drawIconImage(rowIcon, /*restoreTextY=*/true);
                ImGui::TextUnformatted(row.name.c_str());
            }

            // Size column (files only): drawn after the interaction checks so
            // IsItemClicked/IsItemHovered above still refer to the row item.
            if (!row.isDirectory) {
                ImGui::SameLine();
                ImGui::SetCursorPosX(sizeColumnX);
                ImGui::TextDisabled("%s", formatSizeBytes(row.sizeBytes).c_str());
            }

            // Row context menu (ED-6.3): Open (files) + Copy Path — the
            // clipboard goes through ImGui's platform hook (the GLFW backend
            // provides it; the Window API has none of its own).
            if (ImGui::BeginPopupContextItem("##rowContext")) {
                if (!row.isDirectory && ImGui::MenuItem("Open"))
                    openBrowserEntry(row);
                if (ImGui::MenuItem("Copy Path")) {
                    ImGui::SetClipboardText(row.path.string().c_str());
                    VLK_LOG_INFO("Editor: copied browser path '{}'", row.path.string());
                }
                ImGui::EndPopup();
            }

            // The push of an OPEN folder stays active for its descendants; a
            // COLLAPSED folder hides every deeper row until a row at its own
            // depth (or shallower) ends its subtree.
            if (row.isDirectory) {
                if (opened)
                    openFolderDepth = row.depth;
                else
                    collapseDepth = row.depth;
            }

            // Verification hook's toggle:N (flips the folder's stored open
            // state — visible from the next frame, like a real click).
            if (impl.pendingBrowserToggle == row.relPath) {
                impl.pendingBrowserToggle.clear();
                ImGui::GetStateStorage()->SetInt(rowId, opened ? 0 : 1);
                VLK_LOG_INFO("Editor: browser-debug toggled folder '{}' (was {})",
                             row.relPath, opened ? "open" : "closed");
            }

            ImGui::PopID();
        }
        while (openFolderDepth >= 0) {
            ImGui::TreePop(); // folders still open at the end of the listing
            --openFolderDepth;
        }
        if (impl.browserDumpVisible) {
            impl.browserDumpVisible = false;
            VLK_LOG_INFO("Editor: browser-debug visible rows: {} of {} (filter '{}')",
                         visibleRowCount, rows.size(), impl.browser.filter());
            for (const BrowserRow* row : visibleRows) {
                VLK_LOG_INFO("Editor: browser-debug   {}{} {}", row->isDirectory ? "[D]" : "[F]",
                             std::string(static_cast<size_t>(row->depth) * 2, ' '),
                             row->relPath);
            }
        }

        // Enter opens the selected row (double-click equivalent) — but not
        // while a text field owns the keyboard (typing Enter in the filter
        // box is not an open action). Keypad Enter counts too.
        if ((ImGui::IsKeyPressed(ImGuiKey_Enter) ||
             ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) &&
            !ImGui::GetIO().WantTextInput && !impl.browserSelectedRow.empty()) {
            for (const BrowserRow& row : rows) {
                if (row.relPath == impl.browserSelectedRow) {
                    openBrowserEntry(row);
                    break;
                }
            }
        }
    }
    ImGui::EndChild();
    ImGui::End();
}

// -- Script tabs (ED-4), Viewport tab group (ED-7) --------------------------------

/// ED-7: selects a tab of the Viewport's inner tab group: -1 = the Scene
/// tab, [0, scriptTabs.size()) = that script tab. Shared by the inner
/// tab-bar clicks (the ED-6.4 every-tab IsItemClicked rule), the Scripts
/// menu's items and the browser hook's scripttab:N step. The selection +
/// scene-input-gate log fires from drawViewportPanel on the change.
void Editor::selectViewportTab(int index) {
    Impl& impl = *impl_;
    if (index < 0) {
        impl.activeScriptId = -1;
        return;
    }
    if (static_cast<size_t>(index) < impl.scriptTabs.size())
        impl.activeScriptId = static_cast<int64_t>(impl.scriptTabs[static_cast<size_t>(index)].id);
}

/// ED-7: the Scripts menu's browsable open action (the File > Open Project...
/// pattern, ED-6.3): raises + focuses the Assets panel pre-filtered on
/// ".lua" — a double-click / Enter on a script row opens it as a Viewport
/// script tab. The focus change is deferred to the host-window scope
/// (pendingBrowserFocus) so it survives the menu popup stack.
void Editor::openScriptPicker() {
    Impl& impl = *impl_;
    impl.showBrowser = true;
    ensureBrowserRoot();
    impl.browser.setFilter(".lua");
    std::snprintf(impl.browserFilter, sizeof(impl.browserFilter), "%s",
                  impl.browser.filter().c_str());
    impl.pendingBrowserFocus = true;
    VLK_LOG_INFO("Editor: Assets panel raised + focused as the script picker "
                 "(filtered on '.lua') — double-click a .lua to open it as a "
                 "Viewport script tab");
}

/// ED-7: the "Scripts" dropdown, drawn in the Viewport window's toolbar row
/// (content area, next to the transport buttons — visible whatever inner tab
/// is selected, so it can also switch scripts FROM a script tab). Contents:
/// one item per open script (check mark on the active one, " *" when dirty,
/// a disabled placeholder when the list is empty — the ED-6.3 lesson),
/// "Open Script..." (the browsable action above) and "Close" for the current
/// script (dirty tabs get the shared unsaved-changes prompt).
void Editor::drawScriptsMenu() {
    Impl& impl = *impl_;
    if (!ImGui::BeginMenu("Scripts"))
        return;

    if (impl.scriptTabs.empty())
        ImGui::MenuItem("(no scripts open)", nullptr, /*selected=*/false,
                        /*enabled=*/false);
    for (size_t index = 0; index < impl.scriptTabs.size(); ++index) {
        const Impl::ScriptTab& script = impl.scriptTabs[index];
        const std::string label =
            std::format("{}{}", script.path.filename().string(), script.dirty ? " *" : "");
        if (ImGui::MenuItem(label.c_str(), nullptr,
                            /*selected=*/static_cast<int64_t>(script.id) ==
                                impl.activeScriptId))
            selectViewportTab(static_cast<int>(index));
        // ED-9: the script's file icon, right-aligned in the menu row (a
        // MenuItem has no image slot; the image claims no click area).
        const IconCache::Resolved scriptIcon = ensureIcon("file_lua");
        if (scriptIcon.state == IconCache::State::Ready) {
            ImGui::SameLine();
            ImGui::SetCursorPosX(ImGui::GetWindowSize().x -
                                 static_cast<float>(scriptIcon.displaySize) -
                                 ImGui::GetStyle().FramePadding.x * 2.0f);
            drawIconImage(scriptIcon, /*restoreTextY=*/false);
        }
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Open Script..."))
        openScriptPicker();
    if (ImGui::MenuItem("Close", nullptr, /*selected=*/false,
                        /*enabled=*/impl.activeScriptId >= 0)) {
        for (size_t index = 0; index < impl.scriptTabs.size(); ++index) {
            if (static_cast<int64_t>(impl.scriptTabs[index].id) == impl.activeScriptId) {
                requestCloseScriptTab(index);
                break;
            }
        }
    }
    ImGui::EndMenu();
}

int Editor::openScriptTab(const std::filesystem::path& path) {
    Impl& impl = *impl_;
    // Focus the existing tab for this file (opening twice focuses once).
    const std::filesystem::path normalized = path.lexically_normal();
    for (size_t index = 0; index < impl.scriptTabs.size(); ++index) {
        if (impl.scriptTabs[index].path.lexically_normal() == normalized) {
            impl.activeScriptId = static_cast<int64_t>(impl.scriptTabs[index].id);
            VLK_LOG_INFO("Editor: script tab focused: '{}'", path.string());
            return static_cast<int>(index);
        }
    }
    std::string content;
    if (!AssetBrowser::readScriptFile(path, content))
        return -1; // logged by the helper
    Impl::ScriptTab tab;
    tab.path = path;
    tab.buffer = std::move(content);
    tab.id = impl.nextScriptId++;
    const int index = static_cast<int>(impl.scriptTabs.size());
    impl.scriptTabs.push_back(std::move(tab));
    impl.activeScriptId = static_cast<int64_t>(impl.scriptTabs[static_cast<size_t>(index)].id);
    VLK_LOG_INFO("Editor: script tab opened in the Viewport group: '{}' ({} bytes)",
                 path.string(), impl.scriptTabs[static_cast<size_t>(index)].buffer.size());
    return index;
}

void Editor::saveScriptTab(size_t index) {
    Impl& impl = *impl_;
    if (index >= impl.scriptTabs.size())
        return;
    Impl::ScriptTab& script = impl.scriptTabs[index];
    // AssetBrowser::writeScriptFile is the test-covered save path (the
    // Ed4Tests round trip uses it directly).
    if (AssetBrowser::writeScriptFile(script.path, script.buffer)) {
        script.dirty = false;
        VLK_LOG_INFO("Editor: script saved to '{}' ({} bytes)", script.path.string(),
                     script.buffer.size());
        // NOTE (ED-4 scope): saving does NOT hot-reload running LuaScripts —
        // script instances re-read their source on scene reload/play.
    } else {
        VLK_LOG_ERROR("Editor: failed to write script file '{}'", script.path.string());
    }
}

void Editor::requestCloseScriptTab(size_t index) {
    Impl& impl = *impl_;
    if (index >= impl.scriptTabs.size())
        return;
    Impl::ScriptTab& script = impl.scriptTabs[index];

    // Unsaved changes: the shared prompt (Save / Don't Save / Cancel), same
    // as scene tabs. Headless (no editor UI) there is no prompt — close.
    if (script.dirty && impl.initialized) {
        impl.closePromptTabId = static_cast<int64_t>(script.id);
        impl.closePromptIsScript = true;
        impl.closePromptMode = Impl::ClosePromptMode::Tab;
        impl.closePromptTitle = script.path.filename().string();
        // Host-window scope: the modal is begun in drawMainWindow.
        ImGui::OpenPopup("Unsaved Changes");
        VLK_LOG_INFO("Editor: close requested for unsaved script tab '{}' — prompting",
                     impl.closePromptTitle);
        return;
    }
    queueScriptClose(index);
}

void Editor::queueScriptClose(size_t index) {
    Impl& impl = *impl_;
    if (index >= impl.scriptTabs.size())
        return;
    impl.pendingScriptOps.push_back({Impl::ScriptOp::Kind::Close, impl.scriptTabs[index].id});
}

/// Queued script closes (applied at the frame boundary — the top tab bar is
/// mid-iteration when the close is requested). Pure string state: nothing
/// GPU-side, unlike the scene-tab closes.
void Editor::applyPendingScriptOps() {
    Impl& impl = *impl_;
    if (impl.pendingScriptOps.empty())
        return;
    for (const Impl::ScriptOp& op : impl.pendingScriptOps) {
        if (op.kind != Impl::ScriptOp::Kind::Close)
            continue;
        const auto it = std::find_if(impl.scriptTabs.begin(), impl.scriptTabs.end(),
                                     [op](const Impl::ScriptTab& tab) {
                                         return tab.id == op.id;
                                     });
        if (it == impl.scriptTabs.end())
            continue; // already gone
        const std::string name = it->path.filename().string();
        if (static_cast<int64_t>(it->id) == impl.activeScriptId)
            impl.activeScriptId = -1; // the editing surface follows its tab
        impl.scriptTabs.erase(it);
        VLK_LOG_INFO("Editor: script tab closed ('{}')", name);
    }
    impl.pendingScriptOps.clear();
}

// -- Popups (texture preview / mesh info) ----------------------------------------

void Editor::drawTexturePreview() {
    Impl& impl = *impl_;

    // New preview request (browser double-click / verification hook): read
    // the image header (dimensions only — the GPU upload happens lazily in
    // getTextureView on the first popup frame) and open the popup.
    if (!impl.pendingTexturePreviewPath.empty()) {
        impl.texturePreview.assetPath = impl.pendingTexturePreviewPath;
        impl.pendingTexturePreviewPath.clear();
        const std::filesystem::path requested(impl.texturePreview.assetPath);
        const std::filesystem::path absolute = requested.is_absolute()
            ? requested
            : fs::Paths::assetPath(impl.texturePreview.assetPath);
        int width = 0;
        int height = 0;
        int channels = 0;
        impl.texturePreview.headerFailed =
            stbi_info(absolute.string().c_str(), &width, &height, &channels) == 0;
        impl.texturePreview.pixelWidth = static_cast<uint32_t>(std::max(0, width));
        impl.texturePreview.pixelHeight = static_cast<uint32_t>(std::max(0, height));
        ImGui::OpenPopup("Texture Preview");
        VLK_LOG_INFO("Editor: texture preview requested for '{}' ({}x{})",
                     impl.texturePreview.assetPath, impl.texturePreview.pixelWidth,
                     impl.texturePreview.pixelHeight);
    }

    if (!ImGui::BeginPopup("Texture Preview")) {
        // Popup closed (or not yet open): the cached descriptor set goes
        // back to ImGui's pool (deferred — see freeTextureSetSoon).
        if (impl.texturePreview.set != VK_NULL_HANDLE) {
            impl.freeTextureSetSoon(impl.texturePreview.set);
            impl.texturePreview.set = VK_NULL_HANDLE;
            impl.texturePreview.imageView = nullptr;
        }
        return;
    }

    Renderer::OffscreenViewInfo info;
    const bool resolved = impl.renderer != nullptr &&
                          impl.renderer->getTextureView(impl.texturePreview.assetPath, info) &&
                          info.imageView != nullptr;
    if (!resolved) {
        ImGui::Text("Preview unavailable: '%s' could not be loaded",
                    impl.texturePreview.assetPath.c_str());
    } else {
        // Re-wrap when the GPU identity changed (texture created/destroyed —
        // the epoch from getTextureView, same rule as the viewport preview;
        // the replaced set frees deferred — see freeTextureSetSoon).
        if (impl.texturePreview.set == VK_NULL_HANDLE ||
            impl.texturePreview.imageView != info.imageView ||
            impl.texturePreview.generation != info.generation) {
            if (impl.texturePreview.set != VK_NULL_HANDLE)
                impl.freeTextureSetSoon(impl.texturePreview.set);
            impl.texturePreview.set = ImGui_ImplVulkan_AddTexture(
                static_cast<VkImageView>(info.imageView),
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            impl.texturePreview.imageView = info.imageView;
            impl.texturePreview.generation = info.generation;
            VLK_LOG_INFO("Editor: texture preview bound to '{}' (texture epoch {})",
                         impl.texturePreview.assetPath, info.generation);
        }
        // Letterbox into a 512px box.
        float width = static_cast<float>(impl.texturePreview.pixelWidth);
        float height = static_cast<float>(impl.texturePreview.pixelHeight);
        if (width <= 0.0f || height <= 0.0f) {
            width = 128.0f;
            height = 128.0f;
        } else {
            const float scale = std::min(1.0f, 512.0f / std::max(width, height));
            width *= scale;
            height *= scale;
        }
        ImGui::Image(
            static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(impl.texturePreview.set)),
            ImVec2(width, height));
        if (impl.texturePreview.headerFailed)
            ImGui::TextDisabled("%s — image header unreadable",
                                impl.texturePreview.assetPath.c_str());
        else
            ImGui::TextDisabled("%s — %u x %u", impl.texturePreview.assetPath.c_str(),
                                impl.texturePreview.pixelWidth,
                                impl.texturePreview.pixelHeight);
    }
    if (ImGui::Button("Close"))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void Editor::drawMeshInfo() {
    Impl& impl = *impl_;

    // New info request (browser double-click / verification hook): parse the
    // file once (CPU-side MeshLoader — meshes are small) and open the popup.
    if (!impl.pendingMeshInfoPath.empty()) {
        impl.meshInfo = {};
        impl.meshInfo.assetPath = impl.pendingMeshInfoPath;
        impl.pendingMeshInfoPath.clear();
        const MeshData data = loadMesh(impl.meshInfo.assetPath);
        impl.meshInfo.vertexCount = data.vertices.size();
        impl.meshInfo.indexCount = data.indices.size();
        impl.meshInfo.failed = data.vertices.empty() || data.indices.empty();
        impl.meshInfo.parsed = true;
        const std::filesystem::path requested(impl.meshInfo.assetPath);
        const std::filesystem::path absolute =
            requested.is_relative() ? fs::Paths::assetPath(impl.meshInfo.assetPath) : requested;
        std::error_code sizeError;
        impl.meshInfo.fileBytes = std::filesystem::file_size(absolute, sizeError);
        ImGui::OpenPopup("Mesh Info");
        VLK_LOG_INFO("Editor: mesh info for '{}' ({} vertices, {} indices)",
                     impl.meshInfo.assetPath, impl.meshInfo.vertexCount,
                     impl.meshInfo.indexCount);
    }

    if (!ImGui::BeginPopup("Mesh Info"))
        return;
    // ED-9: the file-type icon prefix (nothing drawn while the icon is
    // unavailable — the text fallback is the pre-ED-9 line).
    drawIconImage(ensureIcon("file_mesh"), /*restoreTextY=*/false);
    ImGui::Text("%s", impl.meshInfo.assetPath.c_str());
    ImGui::Separator();
    if (!impl.meshInfo.parsed || impl.meshInfo.failed) {
        ImGui::Text("Not parseable as a mesh.");
    } else {
        // Read-only for now (ED-4): the file stem as the name plus counts.
        ImGui::TextDisabled("name: %s", fs::stem(impl.meshInfo.assetPath).c_str());
        ImGui::Text("vertices: %zu", impl.meshInfo.vertexCount);
        ImGui::Text("indices: %zu", impl.meshInfo.indexCount);
        ImGui::Text("triangles: %zu", impl.meshInfo.indexCount / 3);
        ImGui::TextDisabled("file size: %s", formatSizeBytes(impl.meshInfo.fileBytes).c_str());
    }
    if (ImGui::Button("Close"))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

/// Verification hook for ED-4 (sibling of the pick/play/tab hooks): with
/// VLK_EDITOR_BROWSER_DEBUG set, the editor drives the browser + script tabs
/// on a fixed script — sandbox runs can exercise browser actions and script
/// editing without input automation. Value: semicolon-separated steps, run
/// in order —
///     "list"         log the browser listing (depth, [D]/[F], relPath, size)
///     "filter:TEXT"  set the filter, then log the visible row count
///     "refresh"      force a rescan, then log the visible row count
///     "open:REL"     asset-relative double-click equivalent: .scene -> scene
///                    tab (+ queued activation), .lua -> script tab, .png/
///                    .jpg -> texture preview popup, .gltf/... -> mesh info
///     "scenes"       log the open scene tabs (index, id, title, dirty, tree)
///     "scripts"      log the script tabs (index, id, dirty, path, bytes)
///     "scripttab:N"  ED-7: select a tab of the Viewport's inner tab group
///                    (-1 = the Scene tab, N = the Nth script tab) — the
///                    same selectViewportTab path the Scripts menu and the
///                    tab clicks take
///     "closescript"  ED-7: close the ACTIVE script tab (requestClose-
///                    ScriptTab — a dirty tab opens the unsaved prompt;
///                    resolve it with answer:save|dont|cancel)
///     "answer:save|dont|cancel"  resolve the pending unsaved prompt
///     "edit:TEXT"    replace the ACTIVE script tab's buffer with TEXT
///                    ("\\n" unescapes to a newline) and mark it dirty
///     "save"         save the ACTIVE script tab to disk (the Ctrl+S path)
///     "texture:REL"  texture-preview equivalent (logs the resolved view)
///     "pickproject"  the File > Open Project... picker path
///     "iconinfo"     ED-9: log every icon slot (name -> ready/fallback/
///                    missing, manifest path, display size)
///     "icons:reload" ED-9: the Help > Reload Icons path (re-read the
///                    manifest + re-decode the icon textures)
///     "wait:N"       gate the following steps for N editor frames
///     "quit"         invoke the editor quit callback (graceful shutdown)
/// Example: "list;open:scenes/ui_demo.scene;wait:30;list;
/// open:scripts/ed4_scratch.lua;wait:10;edit:print('edited')\n;save;scripts;
/// texture:textures/checker.png;wait:30;quit".
/// Inert without the env var.
void Editor::updateBrowserDebugHook() {
    Impl& impl = *impl_;
    const uint64_t frame = ++impl.browserDebugFrame;

    if (!impl.browserDebugParsed) {
        impl.browserDebugParsed = true;
        if (const char* spec = std::getenv("VLK_EDITOR_BROWSER_DEBUG")) {
            std::string_view rest = spec;
            bool allParsed = true;
            while (allParsed && !rest.empty()) {
                const size_t separator = rest.find(';');
                const std::string_view item = rest.substr(
                    0, separator == std::string_view::npos ? rest.size() : separator);
                rest = separator == std::string_view::npos
                    ? std::string_view{}
                    : rest.substr(separator + 1);
                auto push = [&](Impl::BrowserDebugStep::Kind kind, std::string text = {},
                                int64_t index = 0) {
                    Impl::BrowserDebugStep step;
                    step.kind = kind;
                    step.text = std::move(text);
                    step.index = index;
                    impl.browserDebugSteps.push_back(std::move(step));
                };
                if (item == "quit") {
                    push(Impl::BrowserDebugStep::Kind::Quit);
                } else if (item == "list") {
                    push(Impl::BrowserDebugStep::Kind::List);
                } else if (item == "refresh") {
                    push(Impl::BrowserDebugStep::Kind::Refresh);
                } else if (item == "scripts") {
                    push(Impl::BrowserDebugStep::Kind::Scripts);
                } else if (item == "scenes") {
                    push(Impl::BrowserDebugStep::Kind::Scenes);
                } else if (item == "save") {
                    push(Impl::BrowserDebugStep::Kind::Save);
                } else if (item == "closescript") {
                    // ED-7: close the ACTIVE script tab (the Scripts menu's
                    // Close item path).
                    push(Impl::BrowserDebugStep::Kind::CloseScript);
                } else if (item.rfind("answer:", 0) == 0) {
                    // ED-7: resolve the pending unsaved-changes prompt the
                    // closescript step may have opened (Save / Don't Save /
                    // Cancel — the shared modal).
                    const std::string verb = std::string(item.substr(7));
                    const int64_t choice = verb == "save" ? 0 : verb == "dont" ? 1 : 2;
                    push(Impl::BrowserDebugStep::Kind::Answer, verb, choice);
                } else if (item.rfind("scripttab:", 0) == 0) {
                    // ED-7: select a tab of the Viewport's inner tab group
                    // (-1 = the Scene tab, N = the Nth script tab) — the
                    // selectViewportTab path the Scripts menu + tab clicks
                    // take.
                    push(Impl::BrowserDebugStep::Kind::ScriptTab, {},
                         std::atoll(std::string(item.substr(10)).c_str()));
                } else if (item == "pickproject") {
                    // ED-6.3: the File > Open Project... picker path (raise +
                    // focus + .vproj filter).
                    push(Impl::BrowserDebugStep::Kind::ProjectPicker);
                } else if (item == "iconinfo") {
                    // ED-9: log every icon slot's state (manifest entry,
                    // ready/fallback/missing, display size).
                    push(Impl::BrowserDebugStep::Kind::IconInfo);
                } else if (item == "icons:reload") {
                    // ED-9: the Help > Reload Icons path (re-read the
                    // manifest + re-decode the textures).
                    push(Impl::BrowserDebugStep::Kind::IconsReload);
                } else if (item.rfind("toggle:", 0) == 0) {
                    // ED-6.3: flip a FOLDER row's open state (the expand/
                    // collapse click path; the row loop applies it).
                    push(Impl::BrowserDebugStep::Kind::Toggle, std::string(item.substr(7)));
                } else if (item == "rows") {
                    // ED-6.3: dump the VISIBLE rows of the next listing pass
                    // (a collapsed folder's children are absent).
                    push(Impl::BrowserDebugStep::Kind::Rows);
                } else if (item.rfind("filter:", 0) == 0) {
                    push(Impl::BrowserDebugStep::Kind::Filter, std::string(item.substr(7)));
                } else if (item.rfind("open:", 0) == 0) {
                    push(Impl::BrowserDebugStep::Kind::Open, std::string(item.substr(5)));
                } else if (item.rfind("edit:", 0) == 0) {
                    push(Impl::BrowserDebugStep::Kind::Edit, std::string(item.substr(5)));
                } else if (item.rfind("texture:", 0) == 0) {
                    push(Impl::BrowserDebugStep::Kind::Texture, std::string(item.substr(8)));
                } else if (item.rfind("wait:", 0) == 0) {
                    Impl::BrowserDebugStep step;
                    step.kind = Impl::BrowserDebugStep::Kind::Wait;
                    step.frames = std::strtoull(std::string(item.substr(5)).c_str(),
                                                nullptr, 10);
                    impl.browserDebugSteps.push_back(std::move(step));
                } else {
                    allParsed = false;
                }
            }
            if (allParsed && !impl.browserDebugSteps.empty()) {
                VLK_LOG_INFO("Editor: browser-debug script armed ({} steps)",
                             impl.browserDebugSteps.size());
            } else {
                VLK_LOG_WARN("Editor: VLK_EDITOR_BROWSER_DEBUG='{}' not understood "
                             "(expected 'list'/'rows'/'toggle:FOLDER'/'filter:TEXT'/"
                             "'refresh'/'open:REL'/'scenes'/'scripts'/'scripttab:N'/"
                             "'closescript'/'answer:save|dont|cancel'/'edit:TEXT'/'save'/"
                             "'texture:REL'/'pickproject'/'iconinfo'/'icons:reload'/"
                             "'wait:N'/'quit', "
                             "semicolon-separated)",
                             spec);
                impl.browserDebugSteps.clear();
            }
        }
    }

    while (impl.browserDebugCursor < impl.browserDebugSteps.size() &&
           frame >= impl.browserDebugDueFrame) {
        const Impl::BrowserDebugStep& step = impl.browserDebugSteps[impl.browserDebugCursor];
        switch (step.kind) {
            case Impl::BrowserDebugStep::Kind::Wait:
                impl.browserDebugDueFrame = frame + step.frames;
                break;
            case Impl::BrowserDebugStep::Kind::List: {
                ensureBrowserRoot();
                const auto& rows = impl.browser.rows();
                VLK_LOG_INFO("Editor: browser-debug listing of '{}' ({} rows, filter '{}')",
                             impl.browser.root().string(), rows.size(),
                             impl.browser.filter());
                for (const BrowserRow& row : rows) {
                    VLK_LOG_INFO("Editor: browser-debug   {}{} {} {}",
                                 std::string(static_cast<size_t>(row.depth) * 2, ' '),
                                 row.isDirectory ? "[D]" : "[F]", row.relPath,
                                 row.isDirectory
                                     ? std::string("dir")
                                     : std::format("{} bytes", row.sizeBytes));
                }
                break;
            }
            case Impl::BrowserDebugStep::Kind::Filter:
                ensureBrowserRoot();
                impl.browser.setFilter(step.text);
                std::snprintf(impl.browserFilter, sizeof(impl.browserFilter), "%s",
                              step.text.c_str());
                VLK_LOG_INFO("Editor: browser-debug filter '{}' -> {} rows", step.text,
                             impl.browser.rows().size());
                break;
            case Impl::BrowserDebugStep::Kind::Refresh:
                ensureBrowserRoot();
                impl.browser.refresh();
                VLK_LOG_INFO("Editor: browser-debug refresh -> {} rows",
                             impl.browser.rows().size());
                break;
            case Impl::BrowserDebugStep::Kind::Open: {
                ensureBrowserRoot();
                BrowserRow row;
                row.path = fs::Paths::assetPath(step.text);
                row.relPath = step.text; // asset-relative == browser-relative
                row.name = row.path.filename().string();
                VLK_LOG_INFO("Editor: browser-debug open '{}'", step.text);
                openBrowserEntry(row);
                break;
            }
            case Impl::BrowserDebugStep::Kind::Scenes: {
                SceneManager& scenes = SceneManager::get();
                VLK_LOG_INFO("Editor: browser-debug scene tabs ({} open, active {}):",
                             scenes.tabCount(), scenes.activeIndex());
                for (int index = 0; index < scenes.tabCount(); ++index) {
                    const SceneTab* tab = scenes.tab(index);
                    VLK_LOG_INFO("Editor: browser-debug   scene {}: id={} title='{}' "
                                 "dirty={} tree={}",
                                 index, tab->id, tab->title(), tab->dirty,
                                 tab->root
                                     ? std::format("attached root '{}' ({} nodes)",
                                                   tab->root->name(), countNodes(tab->root.get()))
                                     : std::string("suspended (serialized state)"));
                }
                break;
            }
            case Impl::BrowserDebugStep::Kind::Scripts:
                VLK_LOG_INFO("Editor: browser-debug script tabs ({} open, active id {}):",
                             impl.scriptTabs.size(), impl.activeScriptId);
                for (size_t index = 0; index < impl.scriptTabs.size(); ++index) {
                    const Impl::ScriptTab& tab = impl.scriptTabs[index];
                    VLK_LOG_INFO("Editor: browser-debug   script {}: id={} dirty={} "
                                 "path='{}' bytes={}",
                                 index, tab.id, tab.dirty, tab.path.string(),
                                 tab.buffer.size());
                }
                break;
            case Impl::BrowserDebugStep::Kind::Edit: {
                if (Impl::ScriptTab* script = impl.activeScriptTab()) {
                    script->buffer = unescapeNewlines(step.text);
                    script->dirty = true;
                    VLK_LOG_INFO("Editor: browser-debug edited script '{}' "
                                 "(now {} bytes, dirty)",
                                 script->path.string(), script->buffer.size());
                } else {
                    VLK_LOG_WARN("Editor: browser-debug edit: no active script tab");
                }
                break;
            }
            case Impl::BrowserDebugStep::Kind::Save: {
                bool saved = false;
                for (size_t index = 0; index < impl.scriptTabs.size(); ++index) {
                    if (static_cast<int64_t>(impl.scriptTabs[index].id) ==
                        impl.activeScriptId) {
                        VLK_LOG_INFO("Editor: browser-debug -> save active script");
                        saveScriptTab(index);
                        saved = true;
                        break;
                    }
                }
                if (!saved)
                    VLK_LOG_WARN("Editor: browser-debug save: no active script tab");
                break;
            }
            case Impl::BrowserDebugStep::Kind::ScriptTab:
                VLK_LOG_INFO("Editor: browser-debug -> select Viewport tab {} "
                             "(-1 = Scene tab, N = script tab N — the Scripts-menu/"
                             "tab-click path)",
                             step.index);
                selectViewportTab(static_cast<int>(step.index));
                break;
            case Impl::BrowserDebugStep::Kind::Answer:
                VLK_LOG_INFO("Editor: browser-debug -> answer '{}'", step.text);
                resolveClosePrompt(static_cast<int>(step.index));
                break;
            case Impl::BrowserDebugStep::Kind::CloseScript: {
                bool closed = false;
                for (size_t index = 0; index < impl.scriptTabs.size(); ++index) {
                    if (static_cast<int64_t>(impl.scriptTabs[index].id) ==
                        impl.activeScriptId) {
                        VLK_LOG_INFO("Editor: browser-debug -> close active script tab");
                        requestCloseScriptTab(index);
                        closed = true;
                        break;
                    }
                }
                if (!closed)
                    VLK_LOG_WARN("Editor: browser-debug closescript: no active script tab");
                break;
            }
            case Impl::BrowserDebugStep::Kind::Texture:
                ensureBrowserRoot();
                VLK_LOG_INFO("Editor: browser-debug texture preview '{}'", step.text);
                impl.pendingTexturePreviewPath = step.text;
                break;
            case Impl::BrowserDebugStep::Kind::ProjectPicker:
                VLK_LOG_INFO("Editor: browser-debug -> open project picker");
                openProjectPicker();
                break;
            case Impl::BrowserDebugStep::Kind::Toggle:
                VLK_LOG_INFO("Editor: browser-debug -> toggle folder '{}'", step.text);
                impl.pendingBrowserToggle = step.text;
                break;
            case Impl::BrowserDebugStep::Kind::Rows:
                impl.browserDumpVisible = true; // the panel logs on its next pass
                break;
            case Impl::BrowserDebugStep::Kind::IconInfo: {
                // ED-9: every icon slot's state (the manifest drives the
                // order — sorted names).
                impl.ensureIconManifest();
                VLK_LOG_INFO("Editor: icon-debug manifest: {} icons, {} wrapped sets",
                             impl.icons.manifestSize(), impl.icons.cachedSetCount());
                for (const std::string& name : impl.icons.manifestNames()) {
                    const IconCache::Resolved icon =
                        impl.icons.ensure(name, impl.renderer);
                    const IconInfo* info = impl.icons.find(name);
                    VLK_LOG_INFO("Editor: icon-debug   '{}' -> {} (path '{}', {}px)",
                                 name, iconStateName(icon.state),
                                 info != nullptr ? info->assetPath : "",
                                 icon.displaySize);
                }
                break;
            }
            case Impl::BrowserDebugStep::Kind::IconsReload:
                VLK_LOG_INFO("Editor: browser-debug -> Reload Icons");
                reloadIcons();
                break;
            case Impl::BrowserDebugStep::Kind::Quit:
                VLK_LOG_INFO("Editor: browser-debug quit");
                if (impl.quitCallback)
                    impl.quitCallback();
                else
                    VLK_LOG_WARN("Editor: browser-debug quit without a quit callback");
                break;
        }
        ++impl.browserDebugCursor;
    }
}

/// Verification hook for ED-5 (sibling of the pick/play/tab/browser hooks):
/// with VLK_EDITOR_PROJECT_DEBUG set, the editor drives the project
/// lifecycle on a fixed script — sandbox runs can prove save → quit →
/// relaunch → open → tabs restored without input automation. Value:
/// semicolon-separated steps, run in order —
///     "newproj"      File > New Project (closes all tabs, fresh session)
///     "open:PATH"    open a .vproj (asset-relative or absolute)
///     "save"         File > Save Project (the current project file)
///     "saveto:PATH"  File > Save Project As... equivalent
///     "addscene:REL" open an asset-relative scene as a new tab
///     "activate:N"   activateTab(N) — queued; follow with wait:N
///     "scenes"       log the session (name/path/dirty/recents + every
///                    scene tab with index/title/path/active marker)
///     "answer:save|dont|cancel"  resolve the pending unsaved prompt
///     "wait:N"       gate the following steps for N editor frames
///     "quit"         invoke the editor quit callback (graceful shutdown)
/// Example (save run): "newproj;wait:5;addscene:scenes/ed5_a.scene;
/// addscene:scenes/ed5_b.scene;activate:1;wait:40;scenes;
/// saveto:ed5_project.vproj;wait:10;scenes;quit" — then relaunch with
/// "open:ed5_project.vproj;wait:40;scenes;quit" to prove the restore.
/// Inert without the env var.
void Editor::updateProjectDebugHook() {
    Impl& impl = *impl_;
    const uint64_t frame = ++impl.projectDebugFrame;

    if (!impl.projectDebugParsed) {
        impl.projectDebugParsed = true;
        if (const char* spec = std::getenv("VLK_EDITOR_PROJECT_DEBUG")) {
            std::string_view rest = spec;
            bool allParsed = true;
            while (allParsed && !rest.empty()) {
                const size_t separator = rest.find(';');
                const std::string_view item = rest.substr(
                    0, separator == std::string_view::npos ? rest.size() : separator);
                rest = separator == std::string_view::npos
                    ? std::string_view{}
                    : rest.substr(separator + 1);
                auto push = [&](Impl::ProjectDebugStep::Kind kind, std::string text = {},
                                int64_t index = 0) {
                    Impl::ProjectDebugStep step;
                    step.kind = kind;
                    step.text = std::move(text);
                    step.index = index;
                    impl.projectDebugSteps.push_back(std::move(step));
                };
                if (item == "quit") {
                    push(Impl::ProjectDebugStep::Kind::Quit);
                } else if (item == "newproj") {
                    push(Impl::ProjectDebugStep::Kind::NewProj);
                } else if (item == "save") {
                    push(Impl::ProjectDebugStep::Kind::Save);
                } else if (item == "scenes") {
                    push(Impl::ProjectDebugStep::Kind::Scenes);
                } else if (item.rfind("saveto:", 0) == 0) {
                    push(Impl::ProjectDebugStep::Kind::SaveTo, std::string(item.substr(7)));
                } else if (item.rfind("open:", 0) == 0) {
                    push(Impl::ProjectDebugStep::Kind::Open, std::string(item.substr(5)));
                } else if (item.rfind("addscene:", 0) == 0) {
                    push(Impl::ProjectDebugStep::Kind::AddScene, std::string(item.substr(9)));
                } else if (item.rfind("activate:", 0) == 0) {
                    push(Impl::ProjectDebugStep::Kind::Activate, {},
                         std::atoll(std::string(item.substr(9)).c_str()));
                } else if (item.rfind("answer:", 0) == 0) {
                    const std::string verb = std::string(item.substr(7));
                    const int64_t choice = verb == "save"  ? 0
                        : verb == "dont"                  ? 1
                                                          : 2;
                    push(Impl::ProjectDebugStep::Kind::Answer, verb, choice);
                } else if (item.rfind("wait:", 0) == 0) {
                    Impl::ProjectDebugStep step;
                    step.kind = Impl::ProjectDebugStep::Kind::Wait;
                    step.frames = std::strtoull(std::string(item.substr(5)).c_str(),
                                                nullptr, 10);
                    impl.projectDebugSteps.push_back(std::move(step));
                } else {
                    allParsed = false;
                }
            }
            if (allParsed && !impl.projectDebugSteps.empty()) {
                VLK_LOG_INFO("Editor: project-debug script armed ({} steps)",
                             impl.projectDebugSteps.size());
            } else {
                VLK_LOG_WARN("Editor: VLK_EDITOR_PROJECT_DEBUG='{}' not understood "
                             "(expected 'newproj'/'open:PATH'/'save'/'saveto:PATH'/"
                             "'addscene:REL'/'activate:N'/'scenes'/"
                             "'answer:save|dont|cancel'/'wait:N'/'quit', "
                             "semicolon-separated)",
                             spec);
                impl.projectDebugSteps.clear();
            }
        }
    }

    while (impl.projectDebugCursor < impl.projectDebugSteps.size() &&
           frame >= impl.projectDebugDueFrame) {
        const Impl::ProjectDebugStep& step =
            impl.projectDebugSteps[impl.projectDebugCursor];
        switch (step.kind) {
            case Impl::ProjectDebugStep::Kind::Wait:
                impl.projectDebugDueFrame = frame + step.frames;
                break;
            case Impl::ProjectDebugStep::Kind::NewProj:
                VLK_LOG_INFO("Editor: project-debug -> new project");
                requestNewProject();
                break;
            case Impl::ProjectDebugStep::Kind::Open:
                VLK_LOG_INFO("Editor: project-debug -> open '{}'", step.text);
                requestOpenProject(step.text);
                break;
            case Impl::ProjectDebugStep::Kind::Save:
                VLK_LOG_INFO("Editor: project-debug -> save");
                saveProject();
                break;
            case Impl::ProjectDebugStep::Kind::SaveTo:
                VLK_LOG_INFO("Editor: project-debug -> save as '{}'", step.text);
                saveProjectAs(step.text);
                break;
            case Impl::ProjectDebugStep::Kind::AddScene: {
                const std::filesystem::path path = fs::Paths::assetPath(step.text);
                const int index = SceneManager::get().openScene(path);
                VLK_LOG_INFO("Editor: project-debug add scene '{}' -> tab {}", step.text,
                             index);
                break;
            }
            case Impl::ProjectDebugStep::Kind::Activate:
                VLK_LOG_INFO("Editor: project-debug -> activate tab {}", step.index);
                activateTab(static_cast<int>(step.index));
                break;
            case Impl::ProjectDebugStep::Kind::Scenes: {
                SceneManager& scenes = SceneManager::get();
                VLK_LOG_INFO("Editor: project-debug session name='{}' path='{}' dirty={} "
                             "recents={} ({} scene tab(s), active {})",
                             impl.project.name, impl.projectPath.string(),
                             impl.projectShapeDirty(), impl.project.recentProjects.size(),
                             scenes.tabCount(), scenes.activeIndex());
                for (int index = 0; index < scenes.tabCount(); ++index) {
                    const SceneTab* tab = scenes.tab(index);
                    VLK_LOG_INFO("Editor: project-debug   tab {}: title='{}' path='{}' "
                                 "dirty={} active={} tree={}",
                                 index, tab->title(), tab->path.string(), tab->dirty,
                                 index == scenes.activeIndex(),
                                 tab->root
                                     ? std::format("attached root '{}' ({} nodes)",
                                                   tab->root->name(),
                                                   countNodes(tab->root.get()))
                                     : std::string("suspended (serialized state)"));
                }
                break;
            }
            case Impl::ProjectDebugStep::Kind::Answer:
                VLK_LOG_INFO("Editor: project-debug -> answer '{}'", step.text);
                resolveClosePrompt(static_cast<int>(step.index));
                break;
            case Impl::ProjectDebugStep::Kind::Quit:
                VLK_LOG_INFO("Editor: project-debug quit");
                if (impl.quitCallback)
                    impl.quitCallback();
                else
                    VLK_LOG_WARN("Editor: project-debug quit without a quit callback");
                break;
        }
        ++impl.projectDebugCursor;
    }
}

/// ED-7: the Scene tab's content of the Viewport's inner tab group — the
/// camera preview, the camera binding/fly update, viewport picking and the
/// gizmo. ONLY called while the Scene tab is selected: a script tab's
/// selection skips this whole scope, which is the scene-input GATE (no
/// picking, no gizmo drawing, no fly camera while a script is edited). The
/// camera BINDING (bindCameras) is the routing source of truth while this
/// runs; with a script tab selected the bindings stick (and the game view is
/// re-fed by the app's per-frame setCamera), and a dead camera is repaired at
/// the frame boundary (rebindDanglingCamera).
void Editor::drawViewportSceneContent() {
    Impl& impl = *impl_;

    // -- Camera preview ---------------------------------------------------------
    float imageRect[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    const bool hasPreview = refreshViewportPreview(imageRect);
    if (!hasPreview) {
        impl.imageHovered = false;
        ImGui::TextDisabled("No camera preview: the active pipeline has no "
                            "offscreen target (apply a pipeline with a scene pass "
                            "rendering into an offscreen target).");
    }

    // -- Camera binding (ED-6.5 preview rule + ED-8.1 game view) ------------------
    // The PREVIEW renders the scene's CameraNode when one exists and playback
    // is off; otherwise the editor-owned camera (useEditorCamera tracks which
    // one — internal state, derived here every frame). Fly input moves the
    // preview's camera; the ED-8.1 routing (bindCameras) then binds the game
    // view too (the scene camera during a session — the Game window's view —
    // falling back to the editor camera when no scene camera exists, and the
    // same active camera as the preview while stopped).
    if (impl.editorCamera == nullptr)
        impl.editorCamera = std::make_unique<CameraNode>("editor-camera");
    CameraNode* sceneCamera = findCamera(impl.sceneRoot);
    const bool stopped = impl.playState == PlayState::Stopped;
    CameraNode* previewCamera =
        (sceneCamera != nullptr && stopped) ? sceneCamera : impl.editorCamera.get();
    impl.useEditorCamera = (previewCamera == impl.editorCamera.get());
    updateFlyCamera(previewCamera);
    bindCameras(previewCamera, sceneCamera);

    // -- Viewport picking + gizmo -----------------------------------------------------
    // Picking runs before the gizmo: the click resolves this frame and the
    // freshly selected node's gizmo appears next frame. IsUsing() here still
    // reflects the gizmo's state from the previous Manipulate, so a click that
    // landed on a handle is suppressed (latched in the gesture).
    if (hasPreview)
        updateViewportPicking();
    drawViewportGizmo();

    // Selection summary (unchanged from the shell).
    if (Node* node = impl.selected) {
        ImGui::Separator();
        ImGui::Indent(6.0f);
        ImGui::Text("Selected: %s (%s)", node->name().c_str(), node->vlkTypeName());
        ImGui::Unindent(6.0f);
    }
}

/// ED-8.1: binds this frame's cameras per view. The PREVIEW camera goes to
/// the editor view (setEditorCamera) when the pipeline separates the views;
/// the GAME view (setCamera — the Game window's view) gets the scene camera
/// while a play session runs, the same active camera as the preview while
/// stopped (ED-6.5 rule), and the editor camera as the no-scene-camera
/// fallback (the Game window notes the mirror). With the default single-view
/// pipeline the preview IS the game view: only setCamera(previewCamera)
/// runs — the pre-ED-8 behavior.
void Editor::bindCameras(CameraNode* previewCamera, CameraNode* sceneCamera) {
    Impl& impl = *impl_;
    if (!impl.renderer || previewCamera == nullptr)
        return;

    CameraNode* gameCamera = previewCamera;
    if (impl.playState != PlayState::Stopped && sceneCamera != nullptr)
        gameCamera = sceneCamera;

    if (pipelineHasEditorView(*impl.renderer)) {
        impl.renderer->setEditorCamera(previewCamera);
        impl.renderer->setCamera(gameCamera);
    } else {
        impl.renderer->setCamera(previewCamera);
    }
    impl.gameWindowCamera = gameCamera;

    // camlog:N play-debug step: log both view bindings per frame (the
    // sandbox verification reads these lines — editor view on the editor
    // camera while playing, game view on the scene camera).
    if (impl.camLogFrames > 0) {
        --impl.camLogFrames;
        VLK_LOG_INFO("Editor: camera bindings — editor view <- '{}' (preview), game view <- "
                     "'{}' ({})",
                     previewCamera->name(), gameCamera->name(),
                     pipelineHasEditorView(*impl.renderer) ? "separate views"
                                                           : "single view (preview = game view)");
    }
}

/// ED-8.2: the Game view — shown while a play session runs. Two hosts:
///  - multi-viewport (X11: the GLFW backend registers the OS-window hooks):
///    a window positioned OUTSIDE the main window's bounds materializes as a
///    real OS window on Play and closes on Stop.
///  - FALLBACK (Wayland: imgui_impl_glfw disables the platform hooks there
///    and ImGui clears the config flag on the first NewFrame): an in-editor
///    panel docked beside the Viewport (a one-shot right-side dock split).
///    Reason logged once. Content is the same: the letterboxed game_color
///    view (the scene camera's render; mirrors the editor camera without a
///    scene camera) + caption.
void Editor::drawGameWindow() {
    Impl& impl = *impl_;
    const bool wanted = impl.playState != PlayState::Stopped && !impl.gameWindowHidden;
    if (!wanted) {
        if (impl.gameWindowWasOpen) {
            impl.gameWindowWasOpen = false;
            VLK_LOG_INFO("Editor: Game window closed (play session over)");
        }
        return;
    }

    // ImGui strips ViewportsEnable itself when the platform backend didn't
    // register the OS-window hooks (Wayland) — that's the fallback signal.
    // VLK_EDITOR_GAME_FALLBACK=1 forces the fallback (verification/escape
    // hatch — also proves the in-editor panel on X11).
    const bool forceFallback = std::getenv("VLK_EDITOR_GAME_FALLBACK") != nullptr;
    const ImGuiIO& io = ImGui::GetIO();
    const bool viewportsUsable =
        !forceFallback && (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) != 0;

    if (viewportsUsable) {
        // -- Popped-out OS window ------------------------------------------------
        // First open: place the window OUTSIDE the main window's bounds (right
        // of it), clamped into the containing monitor's work area so a
        // maximized main window still leaves it visible. Afterwards ImGui
        // remembers the user's move/resize for the session.
        if (!impl.gameWindowPositioned) {
            const ImGuiViewport* mainViewport = ImGui::GetMainViewport();
            constexpr ImVec2 kDefaultSize{640.0f, 360.0f};
            ImVec2 pos{mainViewport->Pos.x + mainViewport->Size.x + 16.0f,
                       mainViewport->Pos.y + 32.0f};
            const ImGuiPlatformIO& platformIo = ImGui::GetPlatformIO();
            const ImGuiPlatformMonitor* monitors = platformIo.Monitors.Data;
            for (int m = 0; m < platformIo.Monitors.Size; ++m) {
                const ImGuiPlatformMonitor& monitor = monitors[m];
                const ImVec2 monitorCenter{monitor.WorkPos.x + monitor.WorkSize.x * 0.5f,
                                           monitor.WorkPos.y + monitor.WorkSize.y * 0.5f};
                const bool mainInside =
                    mainViewport->Pos.x < monitorCenter.x &&
                    monitorCenter.x < mainViewport->Pos.x + mainViewport->Size.x &&
                    mainViewport->Pos.y < monitorCenter.y &&
                    monitorCenter.y < mainViewport->Pos.y + mainViewport->Size.y;
                if (!mainInside)
                    continue;
                if (pos.x + kDefaultSize.x > monitor.WorkPos.x + monitor.WorkSize.x)
                    pos.x = monitor.WorkPos.x + 16.0f; // main window fills the monitor: flip left
                pos.y = std::clamp(pos.y, monitor.WorkPos.y + 8.0f,
                                   monitor.WorkPos.y + monitor.WorkSize.y - kDefaultSize.y - 8.0f);
                break;
            }
            ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
            ImGui::SetNextWindowSize(kDefaultSize, ImGuiCond_Always);
            impl.gameWindowPositioned = true;
        }
        const bool open = ImGui::Begin("Game", &impl.gameWindowHidden);
        if (!impl.gameWindowWasOpen) {
            impl.gameWindowWasOpen = true;
            VLK_LOG_INFO("Editor: Game window opened as an OS window (play session live — "
                         "popped out by ImGui multi-viewport)");
        }
        if (open)
            drawGameWindowContent();
        ImGui::End();
        return;
    }

    // -- In-editor fallback panel (Wayland backend gap) -------------------------
    if (!impl.gameFallbackLogged) {
        impl.gameFallbackLogged = true;
        VLK_LOG_WARN("Editor: multi-viewport OS windows unavailable on this platform "
                     "(imgui_impl_glfw disables them on Wayland) — the Game view falls back "
                     "to an in-editor panel docked beside the Viewport");
    }
    // Dock beside the Viewport: split its dock node once (right side) so both
    // the editor preview and the game view stay visible at the same time.
    if (!impl.gameDockSplitDone) {
        if (const ImGuiWindow* viewportWindow = ImGui::FindWindowByName("Viewport");
            viewportWindow != nullptr && viewportWindow->DockId != 0) {
            ImGuiID gameNode = 0;
            ImGuiID viewportNode = 0;
            ImGui::DockBuilderSplitNode(viewportWindow->DockId, ImGuiDir_Right, 0.4f, &gameNode,
                                        &viewportNode);
            if (gameNode != 0)
                ImGui::SetNextWindowDockID(gameNode, ImGuiCond_Always);
            impl.gameDockSplitDone = true;
        }
    }
    ImGui::SetNextWindowSize(ImVec2(480.0f, 300.0f), ImGuiCond_Appearing);
    if (ImGui::Begin("Game", nullptr, ImGuiWindowFlags_NoCollapse)) {
        if (!impl.gameWindowWasOpen) {
            impl.gameWindowWasOpen = true;
            VLK_LOG_INFO("Editor: Game panel opened (in-editor fallback — docked beside "
                         "the Viewport)");
        }
        drawGameWindowContent();
    }
    ImGui::End();
}

/// The Game window/panel's shared content: the camera caption (the fallback
/// rule, documented in the window) + the letterboxed game_color view.
void Editor::drawGameWindowContent() {
    Impl& impl = *impl_;

    const CameraNode* captionCamera = findCamera(impl.sceneRoot);
    if (captionCamera == nullptr)
        ImGui::TextDisabled("No scene camera — mirroring the editor camera");
    else
        ImGui::Text("Scene camera: %s", captionCamera->name().c_str());
    ImGui::Separator();

    // The game_color view, letterboxed inside the remaining content area
    // (the ED-4 preview pattern: wrap + epoch/generation cache).
    Renderer::OffscreenViewInfo info;
    const bool hasTarget = impl.renderer != nullptr &&
                           impl.renderer->getOffscreenView(kGameColorTarget, info) &&
                           info.imageView != nullptr;
    if (!hasTarget) {
        if (impl.game.set != VK_NULL_HANDLE) {
            impl.freeTextureSetSoon(impl.game.set);
            impl.game = {};
        }
        ImGui::TextDisabled("No game view: the active pipeline has no '%s' target "
                            "(add a scene pass with \"view\": \"game\" rendering into "
                            "game_color).",
                            kGameColorTarget);
        return;
    }

    if (impl.game.set == VK_NULL_HANDLE || impl.game.imageView != info.imageView ||
        impl.game.generation != info.generation) {
        if (impl.game.set != VK_NULL_HANDLE)
            impl.freeTextureSetSoon(impl.game.set);
        impl.game.set =
            ImGui_ImplVulkan_AddTexture(static_cast<VkImageView>(info.imageView),
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        impl.game.imageView = info.imageView;
        impl.game.generation = info.generation;
        impl.game.width = info.width;
        impl.game.height = info.height;
        VLK_LOG_INFO("Editor: Game window bound to '{}' ({}x{}, generation {})",
                     kGameColorTarget, info.width, info.height, info.generation);
    }

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float aspect =
        impl.game.height > 0
            ? static_cast<float>(impl.game.width) / static_cast<float>(impl.game.height)
            : 16.0f / 9.0f;
    const ImVec2 size = letterboxSize(avail, aspect);
    if (size.x >= 1.0f && size.y >= 1.0f) {
        const float offsetX = std::max(0.0f, (avail.x - size.x) * 0.5f);
        const float offsetY = std::max(0.0f, (avail.y - size.y) * 0.5f);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + offsetX);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + offsetY);
        ImGui::Image(
            static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(impl.game.set)), size);
    }
}

void Editor::drawViewportPanel() {
    Impl& impl = *impl_;

    // Flush image: no window padding so the preview fills the panel.
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::Begin("Viewport");
    ImGui::PopStyleVar();
    ImGui::Indent(6.0f);

    // -- Transport toolbar (ED-2): play/pause/stop above the gizmo row -------
    drawPlayToolbar();
    ImGui::SameLine();
    // ED-7: the Scripts dropdown lives in this row (window content area,
    // always visible whatever inner tab is selected — it must be reachable
    // from a script tab too): open scripts as items, a browsable open action
    // (Assets panel raised + filtered on ".lua") and Close for the current.
    drawScriptsMenu();
    ImGui::Separator();

    // -- Toolbar: gizmo operations + snap --------------------------------------
    // ED-6.5: no "Fly camera" checkbox — fly controls (RMB look, WASD+QE move,
    // wheel dolly) are ALWAYS live while the preview image is hovered, and
    // they move the ACTIVE camera (the scene camera when one exists and
    // playback is off, else the editor camera). ED-7: the gestures only get
    // that far while the SCENE tab of the inner tab group below is selected.
    struct OpEntry {
        ImGuizmo::OPERATION operation;
        const char* label;
    };
    constexpr OpEntry gizmoOps[] = {
        {ImGuizmo::TRANSLATE, "Translate"},
        {ImGuizmo::ROTATE, "Rotate"},
        {ImGuizmo::SCALE, "Scale"},
    };
    for (const OpEntry& op : gizmoOps) {
        if (ImGui::RadioButton(op.label, impl.gizmoOperation == op.operation))
            impl.gizmoOperation = op.operation;
        ImGui::SameLine();
    }
    ImGui::Checkbox("Snap", &impl.gizmoSnap);
    ImGui::SameLine();
    ImGui::TextDisabled("Click: select · Shift+click empty space keeps the selection · "
                        "RMB look · WASD+QE move · Wheel dolly — Scene tab only");

    ImGui::Unindent(6.0f);
    ImGui::Separator();

    // -- ED-7 tab-group state + scene-input gate -------------------------------
    // The Viewport is a TAB CONTAINER: [Scene] [Script: foo.lua] ... The
    // Scene tab (preview + picking + gizmos + fly) is live only while the
    // group selects it — a script tab's selection gates ALL scene input
    // (the calls live inside the Scene tab's scope below). The selection
    // and its gate are logged on CHANGES (sandbox verification reads these
    // lines: script opens into the group, menu/hook switches, gate flips).
    const bool sceneTabSelected = impl.activeScriptId < 0;
    const Impl::ScriptTab* activeScript = impl.activeScriptTab();
    const std::string tabKind = sceneTabSelected
        ? std::string("scene")
        : std::format("script '{}'",
                      activeScript ? activeScript->path.filename().string() : std::string("?"));
    if (tabKind != impl.lastViewportTabLog) {
        impl.lastViewportTabLog = tabKind;
        VLK_LOG_INFO("Editor: viewport tab selected: {} — scene input (picking/gizmo/fly) "
                     "{}",
                     tabKind, sceneTabSelected ? "LIVE" : "GATED");
    }
    if (!sceneTabSelected)
        impl.imageHovered = false; // no preview drawn — no hover, no gestures

    if (ImGui::BeginTabBar("ViewportTabs", ImGuiTabBarFlags_None)) {
        // The Scene tab: preview + gizmos + the picking/fly input surface.
        // Never closable (p_open = nullptr, no middle-click close).
        ImGuiTabItemFlags sceneFlags = ImGuiTabItemFlags_NoCloseWithMiddleMouseButton;
        if (sceneTabSelected)
            sceneFlags |= ImGuiTabItemFlags_SetSelected;
        const bool sceneVisible =
            ImGui::BeginTabItem("Scene", /*p_open=*/nullptr, sceneFlags);
        // ED-6.4 rule (same fix as the top bar): IsItemClicked is checked
        // for EVERY tab — BeginTabItem returns FALSE for an unselected tab
        // on its click frame, so a `if (visible)` gate would swallow clicks.
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
            selectViewportTab(-1);
        if (sceneVisible) {
            drawViewportSceneContent();
            ImGui::EndTabItem();
        }

        // Script tabs (ED-7): "Script: <file>" as a stable label, the unsaved
        // dot via ImGuiTabItemFlags_UnsavedDocument, X / middle-click close
        // (with the shared unsaved prompt), editing surface INSIDE the tab.
        for (size_t scriptIndex = 0; scriptIndex < impl.scriptTabs.size(); ++scriptIndex) {
            Impl::ScriptTab& script = impl.scriptTabs[scriptIndex];
            ImGuiTabItemFlags flags = ImGuiTabItemFlags_None;
            if (script.dirty)
                flags |= ImGuiTabItemFlags_UnsavedDocument;
            if (static_cast<int64_t>(script.id) == impl.activeScriptId)
                flags |= ImGuiTabItemFlags_SetSelected;
            bool open = true;
            const std::string label =
                std::format("Script: {}", script.path.filename().string());
            const bool visible = ImGui::BeginTabItem(label.c_str(), &open, flags);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
                selectViewportTab(static_cast<int>(scriptIndex));
            if (visible) {
                // The script editing surface (the ED-4 "Script Editor" window,
                // now embedded in its tab): source file + Save + state, then
                // the multiline buffer.
                ImGui::Indent(6.0f);
                ImGui::TextDisabled("%s", script.path.string().c_str());
                ImGui::SameLine();
                // ED-9: the save-icon button (the text button as fallback).
                const IconButtonResult save =
                    iconButton("##scriptSave", "save", "Save the script to disk (Ctrl+S)");
                if (save.drawn ? save.clicked : ImGui::Button("Save")) {
                    for (size_t saveIndex = 0; saveIndex < impl.scriptTabs.size();
                         ++saveIndex) {
                        if (static_cast<int64_t>(impl.scriptTabs[saveIndex].id) ==
                            impl.activeScriptId) {
                            saveScriptTab(saveIndex);
                            break;
                        }
                    }
                }
                ImGui::SameLine();
                ImGui::TextDisabled("%s", script.dirty ? "unsaved changes" : "saved");
                // Scope note: plain text this milestone (monospace bake +
                // syntax highlighting are future work); saving does not
                // hot-reload scripts.
                ImGui::TextDisabled("plain text · monospace bake: future work · saving "
                                    "does not hot-reload running LuaScripts (re-read on "
                                    "scene reload/play)");
                // The editable buffer: std::string-backed via the resize
                // callback (the widget grows the string instead of a
                // fixed-capacity char array).
                ImGui::InputTextMultiline("##script", script.buffer.data(),
                                          script.buffer.size() + 1,
                                          ImVec2(-FLT_MIN, -FLT_MIN),
                                          ImGuiInputTextFlags_CallbackResize,
                                          scriptBufferResizeCallback, &script.buffer);
                if (ImGui::IsItemEdited())
                    script.dirty = true;
                ImGui::Unindent(6.0f);
                ImGui::EndTabItem();
            }
            if (!open)
                requestCloseScriptTab(scriptIndex); // X button or middle-click
        }
        ImGui::EndTabBar();
    } else {
        // The bar is skipped (collapsed window): nothing is hovered, and the
        // gated scene content above never ran — keep the gesture state dead.
        impl.imageHovered = false;
    }
    ImGui::End();
}

// ---------------------------------------------------------------------------
// Panels — stats
// ---------------------------------------------------------------------------

void Editor::drawStatsPanel() {
    Impl& impl = *impl_;
    if (!impl.showStats)
        return;

    ImGui::Begin("Stats");
    const ImGuiIO& io = ImGui::GetIO();
    if (io.Framerate > 0.0f)
        ImGui::Text("FPS: %.1f  (%.2f ms/frame)", io.Framerate, 1000.0f / io.Framerate);
    else
        ImGui::Text("FPS: --");
    ImGui::Text("Nodes: %u", impl.nodeCount);
    const char* playStateName = impl.playState == PlayState::Playing ? "playing"
        : impl.playState == PlayState::Paused                        ? "paused"
                                                                     : "stopped";
    ImGui::Text("Simulation: %s", playStateName);

    const SceneManager& scenes = SceneManager::get();
    const SceneTab* tab = scenes.activeTab();
    const std::string sceneName = tab ? tab->title() : std::string("(none)");
    ImGui::TextDisabled("Scene: %s", sceneName.c_str());
    if (scenes.tabCount() > 0)
        ImGui::TextDisabled("Tabs: %d (active %d)", scenes.tabCount(), scenes.activeIndex());
    ImGui::End();
}

} // namespace vlk
