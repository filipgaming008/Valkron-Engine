#include "vlk/Editor/Editor.hpp"

#include "vlk/Core/Assert.hpp"
#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Node/Node.hpp"
#include "vlk/Node/NodeTypeRegistry.hpp"
#include "vlk/Node/TransformNode.hpp"
#include "vlk/Physics/RigidBodyNode.hpp"
#include "vlk/Render/Camera.hpp"
#include "vlk/Render/Renderer.hpp"
#include "vlk/Scene/SceneManager.hpp"
#include "vlk/Serialize/JsonSerializer.hpp"
#include "vlk/Serialize/Serialize.hpp"
#include "vlk/Window/Window.hpp"

#include <imgui.h>
#include <imgui_internal.h>
#include <backends/imgui_impl_glfw.h>
#include <backends/imgui_impl_vulkan.h>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <string>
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
    bool playing = true;
    std::function<void()> quitCallback;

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

    // -- Deferred hierarchy operations -------------------------------------------
    struct PendingOp {
        enum class Kind { Delete, Reparent };
        Kind kind = Kind::Delete;
        Node* node = nullptr;
        Node* target = nullptr; // reparent destination
    };
    std::vector<PendingOp> pendingOps;
};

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

    if (!impl.initialized)
        return;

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
    impl_->sceneRoot = sceneRoot;
    if (impl_->selected && !isNodeInTree(sceneRoot, impl_->selected))
        impl_->selected = nullptr;
}

Node* Editor::selectedNode() const { return impl_->selected; }

void Editor::selectNode(Node* node) { impl_->selected = node; }

bool Editor::wantsKeyboard() const {
    return impl_->initialized && ImGui::GetIO().WantCaptureKeyboard;
}

bool Editor::wantsMouse() const {
    return impl_->initialized && ImGui::GetIO().WantCaptureMouse;
}

bool Editor::playing() const { return impl_->playing; }

void Editor::setPlaying(bool playing) { impl_->playing = playing; }

void Editor::setQuitCallback(std::function<void()> callback) {
    impl_->quitCallback = std::move(callback);
}

// ---------------------------------------------------------------------------
// Editor — deferred hierarchy operations
// ---------------------------------------------------------------------------

void Editor::applyPendingNodeDestruction() {
    Impl& impl = *impl_;
    if (impl.pendingOps.empty())
        return;

    for (const Impl::PendingOp& op : impl.pendingOps) {
        switch (op.kind) {
            case Impl::PendingOp::Kind::Delete: {
                // The node may have gone away through another operation or a
                // scene switch since the menu click.
                if (!isNodeInTree(impl.sceneRoot, op.node))
                    continue;
                if (impl.selected == op.node)
                    impl.selected = nullptr;
                VLK_LOG_INFO("Editor: deleted node '{}'", op.node->name());
                op.node->destroyTree();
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
                }
                break;
            }
        }
    }
    impl.pendingOps.clear();
}

// ---------------------------------------------------------------------------
// Editor — per-frame render
// ---------------------------------------------------------------------------

void Editor::render(CommandBuffer* cmd) {
    Impl& impl = *impl_;
    if (!impl.initialized || cmd == nullptr || cmd->native() == nullptr)
        return;

    // A scene switch or deferred delete may have destroyed the selection.
    if (impl.selected && !isNodeInTree(impl.sceneRoot, impl.selected))
        impl.selected = nullptr;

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

    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();

    drawMainWindow();
    drawHierarchyPanel();
    drawInspectorPanel();
    drawViewportPanel();
    drawStatsPanel();

    ImGui::Render();

    // Hand the frame's draw data to the renderer: endFrame() records it into
    // the final swapchain pass, after every pipeline pass has run.
    impl.renderer->renderImGui(ImGui::GetDrawData());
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

    if (ImGui::BeginMenuBar()) {
        if (ImGui::BeginMenu("File")) {
            if (ImGui::MenuItem("New Scene"))
                requestNewScene();
            ImGui::Separator();
            const std::filesystem::path scenePath = SceneManager::get().currentScenePath();
            const bool canSave = !scenePath.empty() && SceneManager::get().currentScene();
            if (ImGui::MenuItem("Save Scene", nullptr, /*selected=*/false, canSave))
                saveCurrentScene();
            ImGui::Separator();
            if (ImGui::MenuItem("Quit", "Alt+F4")) {
                if (impl.quitCallback)
                    impl.quitCallback();
                else
                    VLK_LOG_WARN("Editor: no quit callback wired; ignoring Quit");
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("View")) {
            ImGui::MenuItem("Hierarchy", nullptr, &impl.showHierarchy);
            ImGui::MenuItem("Inspector", nullptr, &impl.showInspector);
            ImGui::MenuItem("Stats", nullptr, &impl.showStats);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Help")) {
            if (ImGui::MenuItem("About Valkron"))
                ImGui::OpenPopup("About Valkron");
            ImGui::EndMenu();
        }
        // Play controls: the application loop consults playing() before its
        // physics/update ticks (rendering continues either way).
        ImGui::SameLine(ImGui::GetWindowWidth() - 110.0f);
        ImGui::Checkbox("Playing", &impl.playing);
        ImGui::EndMenuBar();
    }

    if (ImGui::BeginPopupModal("About Valkron", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("%s v%s", VLK_ENGINE_NAME, VLK_VERSION_STRING);
        ImGui::Separator();
        ImGui::TextDisabled("C++23 engine: Vulkan renderer, Jolt physics, Lua scripting.");
        ImGui::TextDisabled("Editor shell (milestone B).");
        if (ImGui::Button("Close"))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    const ImGuiID dockspaceId = ImGui::GetID("ValkronEditorDockSpace");
    buildDefaultDockLayout(dockspaceId, viewport->WorkSize.x, viewport->WorkSize.y);
    ImGui::DockSpace(dockspaceId, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_None);
    ImGui::End();
}

/// Installs the initial dock layout (left: hierarchy, right: inspector,
/// center: viewport, bottom: stats) unless a layout already exists (imgui.ini
/// persistence or the user's own arrangement).
void Editor::buildDefaultDockLayout(uint32_t dockspaceId, float width, float height) {
    if (ImGui::DockBuilderGetNode(dockspaceId) != nullptr)
        return;

    ImGui::DockBuilderRemoveNode(dockspaceId);
    ImGui::DockBuilderAddNode(dockspaceId, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspaceId, ImVec2(width, height));

    ImGuiID left = 0;
    ImGuiID right = 0;
    ImGuiID bottom = 0;
    ImGuiID center = 0;
    ImGui::DockBuilderSplitNode(dockspaceId, ImGuiDir_Left, 0.20f, &left, &center);
    ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.26f, &right, &center);
    ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.22f, &bottom, &center);
    ImGui::DockBuilderDockWindow("Hierarchy", left);
    ImGui::DockBuilderDockWindow("Inspector", right);
    ImGui::DockBuilderDockWindow("Viewport", center);
    ImGui::DockBuilderDockWindow("Stats", bottom);
    ImGui::DockBuilderFinish(dockspaceId);
}

// ---------------------------------------------------------------------------
// Panels — scene I/O
// ---------------------------------------------------------------------------

void Editor::requestNewScene() {
    const std::filesystem::path scenePath = fs::Paths::assetPath("scenes/sandbox.scene");
    if (!fs::fileExists(scenePath.string())) {
        VLK_LOG_WARN("Editor: default scene '{}' not found", scenePath.string());
        return;
    }
    // Deferred: the scene switch applies at the frame boundary (never while
    // nodes/meshes are being recorded into the open command buffer).
    SceneManager::get().changeScene(scenePath);
    VLK_LOG_INFO("Editor: new scene requested ({})", scenePath.string());
}

void Editor::saveCurrentScene() {
    SceneManager& scenes = SceneManager::get();
    Node* scene = scenes.currentScene();
    const std::filesystem::path path = scenes.currentScenePath();
    if (scene == nullptr || path.empty())
        return;

    SerializeNode sceneTree;
    sceneTree.makeObject();
    {
        Serializer saver(sceneTree, true);
        scene->vlkSerialize(saver);
    }
    SerializeNode document;
    document.makeObject();
    document["scene"] = sceneTree; // same wrapper the scene loader accepts

    if (fs::writeFileText(path.string(), JsonSerializer::toJson(document, 2)))
        VLK_LOG_INFO("Editor: scene saved to '{}'", path.string());
    else
        VLK_LOG_ERROR("Editor: failed to write scene file '{}'", path.string());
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
        if (drawInspectorValue(key.c_str(), value) && ImGui::IsItemDeactivatedAfterEdit())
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
    }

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
/// the value was edited this frame.
bool Editor::drawInspectorValue(const char* label, SerializeNode& value) {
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
                if (ImGui::DragFloat3(label, v, 0.1f)) {
                    value.asArray()[0] = static_cast<double>(v[0]);
                    value.asArray()[1] = static_cast<double>(v[1]);
                    value.asArray()[2] = static_cast<double>(v[2]);
                    impl.editedThisFrame = true;
                    return true;
                }
                return false;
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
                    drawInspectorValue(elementLabel.c_str(), element);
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
                    drawInspectorValue(childKey.c_str(), childValue);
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
// Panels — viewport + stats
// ---------------------------------------------------------------------------

void Editor::drawViewportPanel() {
    Impl& impl = *impl_;
    ImGui::Begin("Viewport");

    ImGui::TextDisabled("The scene renders to the window (no camera preview in this build).");
    if (Node* node = impl.selected) {
        ImGui::Separator();
        ImGui::Text("Selected: %s (%s)", node->name().c_str(), node->vlkTypeName());
    }

    if (CameraNode* camera = findCamera(impl.sceneRoot)) {
        ImGui::Separator();
        ImGui::Text("Camera '%s'", camera->name().c_str());
        ImGui::Text("FOV %.0f   near %.2f   far %.0f", camera->fovDegrees, camera->nearPlane,
                    camera->farPlane);
        const glm::vec3 position = camera->worldPosition();
        ImGui::Text("Position: %.2f, %.2f, %.2f", position.x, position.y, position.z);
    }
    ImGui::End();
}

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
    ImGui::Text("Playing: %s", impl.playing ? "yes" : "paused");

    const std::filesystem::path scenePath = SceneManager::get().currentScenePath();
    const std::string sceneName = scenePath.empty() ? std::string("(none)")
                                                    : scenePath.filename().string();
    ImGui::TextDisabled("Scene: %s", sceneName.c_str());
    ImGui::End();
}

} // namespace vlk
