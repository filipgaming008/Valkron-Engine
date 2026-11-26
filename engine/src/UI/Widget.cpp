#include "vlk/UI/Widget.hpp"

#include "vlk/Core/Hash.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Event/EventBus.hpp"
#include "vlk/Event/EngineEvents.hpp"
#include "vlk/Serialize/Serialize.hpp"
#include "vlk/UI/NineSlice.hpp"
#include "vlk/UI/UIRenderer.hpp"

#include <algorithm>
#include <vector>

namespace vlk {

// -- Layout ------------------------------------------------------------------

void WidgetNode::layout(const UIRect& parentRect) {
    // Godot-style anchors+offsets: each edge = anchored corner position plus
    // its offset (offsets.x/y = distance from min corner, offsets.z/w =
    // distance from max corner; equal anchors => offsets.z/w are measured
    // from the same edge as x/y). Chrome widgets (MenuBar/Dialog) resolve
    // the parent rect to the screen via layoutParentRect.
    const UIRect resolvedParent = layoutParentRect(parentRect);
    const float minX = resolvedParent.x + anchors.x * resolvedParent.width + offsets.x;
    const float minY = resolvedParent.y + anchors.y * resolvedParent.height + offsets.y;
    const float maxX = resolvedParent.x + anchors.z * resolvedParent.width + offsets.z;
    const float maxY = resolvedParent.y + anchors.w * resolvedParent.height + offsets.w;

    rect.x = minX;
    rect.y = minY;
    rect.width = std::max(0.0f, maxX - minX);
    rect.height = std::max(0.0f, maxY - minY);

    // Children arrange themselves within this rect (containers override the
    // hook and position their children sequentially instead).
    arrangeChildren(rect);
}

void WidgetNode::arrangeChildren(const UIRect& contentRect) {
    // Default arrangement: children position themselves from their own
    // anchors+offsets within this widget's rect.
    forEachChild([contentRect](Node& child) {
        if (auto* widget = dynamic_cast<WidgetNode*>(&child))
            widget->layout(contentRect);
    }, /*recursive=*/false);
}

void WidgetNode::layoutChildren() {
    arrangeChildren(rect);
}

glm::vec2 WidgetNode::preferredSize() const {
    // The offsets span: the size under equal (absolute-positioning) anchors.
    // Content widgets (Label) and containers override this.
    return {std::max(0.0f, offsets.z - offsets.x), std::max(0.0f, offsets.w - offsets.y)};
}

// -- Event wiring (mouse interaction) ------------------------------------------
//
// UI-5 capture contract (see WidgetNode's class-level doc): the base routing
// implements the OUTSIDE half — while a popup/dialog owns the capture,
// widgets outside it freeze their hover, and their clicks are consumed
// (closing the popup when its contract says so) instead of reacting.

void WidgetNode::onStart() {
    auto* self = this;
    mouseMoved_ = EventBus::get().subscribe<MouseMoved>([self](const MouseMoved& e) {
        trackCursorPosition({static_cast<float>(e.x), static_cast<float>(e.y)});
        if (const WidgetNode* capture = captureRoot();
            capture != nullptr && !capture->captures(*self))
            return false; // hover frozen behind an open popup/dialog
        const bool inside = self->hitTest({static_cast<float>(e.x), static_cast<float>(e.y)});
        if (inside && !self->hovered) {
            self->hovered = true;
            self->onMouseEnter();
        } else if (!inside && self->hovered) {
            self->hovered = false;
            self->onMouseExit();
        }
        return false;
    });
    mousePressed_ = EventBus::get().subscribe<MouseButtonPressed>(
        [self](const MouseButtonPressed& e) {
            if (WidgetNode* capture = captureRoot();
                capture != nullptr && !capture->captures(*self)) {
                // Click outside the open popup/dialog: consume it (nothing
                // behind reacts); menus close themselves, dialogs stay open.
                if (self->visible && self->hovered &&
                    (e.button == 0 || e.button == 1)) {
                    if (capture->closesOnOutsideClick())
                        capture->onCaptureOutsideClick();
                    return true;
                }
                return false;
            }
            // Clicks require the cursor to be over the widget (hover state is
            // maintained by MouseMoved; the button event carries no position).
            if (self->visible && self->hovered) {
                if (e.button == 0) {
                    self->onMouseDown(self->rect.center());
                    return true; // consumed: widgets below don't react
                }
                if (e.button == 1) { // UI-5: right-click opens the context menu
                    self->onContextMenu(lastCursorPosition());
                    return true;
                }
            }
            return false;
        });
    mouseReleased_ = EventBus::get().subscribe<MouseButtonReleased>(
        [self](const MouseButtonReleased& e) {
            if (e.button == 0) {
                if (const WidgetNode* capture = captureRoot();
                    capture != nullptr && !capture->captures(*self)) {
                    self->pressed = false; // release behind a modal: swallowed
                    return false;
                }
                if (self->pressed) {
                    self->onMouseUp(self->rect.center());
                }
            }
            return false;
        });
}

void WidgetNode::onDestroy() {
    mouseMoved_.unsubscribe();
    mousePressed_.unsubscribe();
    mouseReleased_.unsubscribe();
}

// -- Popups, modality + input capture (UI-5) -------------------------------------

namespace {

glm::vec2& lastCursorPos() {
    static glm::vec2 position;
    return position;
}

std::vector<WidgetNode*>& captureStack() {
    static std::vector<WidgetNode*> stack;
    return stack;
}

WidgetNode::ContextMenuOpener& contextMenuOpenerFn() {
    static WidgetNode::ContextMenuOpener opener = nullptr;
    return opener;
}

/// Queued context-menu opens (see WidgetNode::onContextMenu's deferral
/// contract).
struct DeferredContextMenu {
    std::weak_ptr<WidgetNode> owner;
    glm::vec2 point;
};
std::vector<DeferredContextMenu>& deferredContextMenus() {
    static std::vector<DeferredContextMenu> queue;
    return queue;
}

} // namespace

WidgetNode* WidgetNode::captureRoot() {
    auto& stack = captureStack();
    return stack.empty() ? nullptr : stack.back();
}

void WidgetNode::pushCapture(WidgetNode* popupRoot) {
    captureStack().push_back(popupRoot);
}

void WidgetNode::popCapture(WidgetNode* popupRoot) {
    auto& stack = captureStack();
    for (size_t i = stack.size(); i > 0; --i) {
        if (stack[i - 1] == popupRoot) {
            stack.erase(stack.begin() + static_cast<long>(i) - 1);
            return;
        }
    }
}

glm::vec2 WidgetNode::lastCursorPosition() {
    return lastCursorPos();
}

void WidgetNode::trackCursorPosition(const glm::vec2 position) {
    lastCursorPos() = position;
}

void WidgetNode::setContextMenuOpener(const ContextMenuOpener opener) {
    contextMenuOpenerFn() = opener;
}

void WidgetNode::onContextMenu(const glm::vec2 point) {
    if (contextMenu.empty())
        return;
    if (contextMenuOpenerFn() == nullptr)
        return;
    // Deferred (see the header's deferral contract): the opener starts a
    // PopupMenu subtree, which subscribes to the bus — illegal inside a
    // publish/dispatch (handlers run under the bus lock).
    try {
        deferredContextMenus().push_back(
            {std::weak_ptr<WidgetNode>(
                 std::dynamic_pointer_cast<WidgetNode>(shared_from_this())),
             point});
    } catch (const std::bad_weak_ptr&) {
        // Not shared-owned: it cannot be kept alive for the deferred open.
        VLK_LOG_WARN("WidgetNode: context menu on a non-shared-owned widget "
                     "is ignored");
    }
}

void WidgetNode::flushDeferredContextMenus() {
    auto& queue = deferredContextMenus();
    if (queue.empty())
        return;
    const std::vector<DeferredContextMenu> pending = std::move(queue);
    queue.clear();
    for (const DeferredContextMenu& entry : pending) {
        const std::shared_ptr<WidgetNode> owner = entry.owner.lock();
        if (owner == nullptr || owner->contextMenu.empty())
            continue; // destroyed or its menu cleared meanwhile
        if (const ContextMenuOpener opener = contextMenuOpenerFn())
            opener(*owner, entry.point);
    }
}

void WidgetNode::vlkSerializeWidget(Serializer& s) {
    s.field("anchors", anchors);
    s.field("offsets", offsets);
    s.field("color", color);
    s.field("visible", visible);
    s.field("focusable", focusable);
    s.field("opacity", opacity);
    s.field("hoverFadeSeconds", hoverFadeSeconds);

    SerializeNode& raw = s.raw();
    if (s.isSaving()) {
        // Scene-level theme hint: written only when set (the root-panel
        // convention), re-applied on load through UIRenderer::applyThemeHint.
        if (!themeHint.empty())
            raw["theme"] = themeHint;
        // Right-click context menu (UI-5): item labels, written only when
        // the property lists any.
        if (!contextMenu.empty()) {
            SerializeNode& menuArray = raw["contextMenu"];
            menuArray.makeArray();
            for (const std::string& item : contextMenu)
                menuArray.push(SerializeNode(item));
        }
        // Partial style override: only non-zeroed fields are written — they
        // are the ones that win; zeroed fields reload as absent = inherit.
        if (styleOverride && WidgetStyle::anySet(*styleOverride)) {
            SerializeNode& overNode = raw["styleOverride"];
            overNode.makeObject();
            Serializer overSerializer(overNode, true);
            const auto writeColor = [&](std::string_view key, glm::vec4& value) {
                if (WidgetStyle::isSet(value))
                    overSerializer.field(key, value);
            };
            const auto writeScalar = [&](std::string_view key, float& value) {
                if (WidgetStyle::isSet(value))
                    overSerializer.field(key, value);
            };
            writeColor("background", styleOverride->background);
            writeColor("backgroundHover", styleOverride->backgroundHover);
            writeColor("backgroundPressed", styleOverride->backgroundPressed);
            writeColor("backgroundFocused", styleOverride->backgroundFocused);
            writeColor("textColor", styleOverride->text);
            writeColor("accent", styleOverride->accent);
            writeColor("borderColor", styleOverride->borderColor);
            writeColor("sliceInsets", styleOverride->sliceInsets);
            writeScalar("fontSize", styleOverride->fontSize);
            writeScalar("cornerRadius", styleOverride->cornerRadius);
            writeScalar("borderWidth", styleOverride->borderWidth);
            if (!styleOverride->texturePath.empty())
                overSerializer.field("texturePath", styleOverride->texturePath);
        }
    } else {
        if (const SerializeNode* themeNode = raw.find("theme");
            themeNode != nullptr && themeNode->isString()) {
            themeHint = themeNode->asString();
            if (!themeHint.empty())
                UIRenderer::get().applyThemeHint(themeHint);
        }
        if (const SerializeNode* menuArray = raw.find("contextMenu");
            menuArray != nullptr && menuArray->isArray()) {
            contextMenu.clear();
            for (size_t i = 0; i < menuArray->size(); ++i) {
                if (const SerializeNode* entry = menuArray->at(i);
                    entry != nullptr && entry->isString())
                    contextMenu.push_back(entry->asString());
            }
        }
        if (const SerializeNode* overNode = raw.find("styleOverride");
            overNode != nullptr && overNode->isObject()) {
            // Load onto a zeroed style: fields the file omits stay zeroed
            // (inherit from the theme / member defaults).
            styleOverride.emplace(WidgetStyle::zeroed());
            Serializer overSerializer(*const_cast<SerializeNode*>(overNode), false);
            styleOverride->vlkSerialize(overSerializer);
        }
    }
}

// -- Style resolution (UI-2 theming) ---------------------------------------------

/// Base fallback layer: the generic widget color paints the background (the
/// pre-theming look for Panel and the layout containers).
WidgetStyle WidgetNode::defaultStyle() const {
    WidgetStyle style;
    style.background = color;
    return style;
}

WidgetStyle WidgetNode::resolvedStyle(const Theme& theme) const {
    // Per-field chain: member defaults -> theme entry -> override (each layer
    // only replaces the fields it actually sets — zero-inherit).
    WidgetStyle resolved = defaultStyle();
    if (const WidgetStyle* themed = theme.find(vlkTypeName()))
        resolved = WidgetStyle::blend(resolved, *themed);
    if (styleOverride)
        resolved = WidgetStyle::blend(resolved, *styleOverride);
    return resolved;
}

// -- Animation (UI-3 visual richness) ---------------------------------------------

void WidgetNode::onUpdate(float dt) {
    // Deferred context-menu opens land here (they must not run inside an
    // EventBus dispatch — see onContextMenu's deferral contract).
    flushDeferredContextMenus();

    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());
    if (!fadeStarted_) {
        // First tick: anchor the fade state at the at-rest color — the color
        // the widget shows before any interaction (state flips may already
        // have happened; they fade FROM this).
        fadeTo_ = style.stateBackground(false, false, false);
        fadeStarted_ = true;
    }
    // Lazy retarget: the interaction state can flip anywhere (event
    // subscriptions, tests, scripts) — the tick notices the changed state
    // color and (re)starts the linear fade, leaving from the color currently
    // shown: the state being left when settled, the in-flight blend
    // otherwise (so mid-fade flips continue smoothly).
    const glm::vec4 target = style.stateBackground(hovered, pressed, focused);
    if (target != fadeTo_) {
        fadeFrom_ = fadeElapsed_ >= hoverFadeSeconds ? fadeTo_ : fadeColor_;
        fadeTo_ = target;
        fadeElapsed_ = 0.0f;
    }
    if (fadeElapsed_ < hoverFadeSeconds) {
        fadeElapsed_ += dt;
        const float t = std::clamp(fadeElapsed_ / hoverFadeSeconds, 0.0f, 1.0f);
        onStyleTransition(t);
    }
}

void WidgetNode::onStyleTransition(float t) {
    fadeColor_ = glm::mix(fadeFrom_, fadeTo_, t);
}

glm::vec4 WidgetNode::displayedBackground(const WidgetStyle& style) const {
    const glm::vec4 target = style.stateBackground(hovered, pressed, focused);
    // Settled, never ticked, or a state flip that no tick has seen yet: the
    // painted color IS the resolved style's — bitwise, so theme-driven tests
    // see exact colors. Only an in-flight fade blends.
    if (!fadeStarted_ || target != fadeTo_ || fadeElapsed_ >= hoverFadeSeconds)
        return target;
    return fadeColor_;
}

// -- Painting (milestone D) -----------------------------------------------------

namespace {

/// The (width, height, cornerRadius, borderWidth) SDF shape pushed with the
/// widget's quads (UI-3): radius/border clamped to the rect so degenerate
/// sizes render sane.
glm::vec4 sdfShape(const UIRect& rect, const WidgetStyle& style) {
    const float minHalf = 0.5f * std::min(rect.width, rect.height);
    const float radius = std::clamp(style.cornerRadius, 0.0f, minHalf);
    const float border = std::clamp(style.borderWidth, 0.0f, std::max(0.0f, minHalf - 1.0f));
    return {rect.width, rect.height, radius, border};
}

/// The ring color: the authored style borderColor, or derived from the fill
/// (55% — the classic darker-edge look, matching the pre-UI-3 Button ring).
glm::vec4 sdfBorderColor(const WidgetStyle& style, const glm::vec4& fill) {
    if (WidgetStyle::isSet(style.borderColor))
        return style.borderColor;
    return {fill.r * 0.55f, fill.g * 0.55f, fill.b * 0.55f, fill.a};
}

} // namespace

/// Default visuals: one SDF-shaped quad covering the widget rect with the
/// displayed (fade-aware) state background — rounded corners + an optional
/// border ring from the resolved style's cornerRadius/borderWidth (flat when
/// both are zero). The uv carries the pixel position within the rect for the
/// fragment-stage SDF.
void WidgetNode::onPaint(UIBatch& batch) {
    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());
    const glm::vec4 fill = displayedBackground(style);
    batch.addSdfRect(rect, applyOpacity(fill), sdfShape(rect, style),
                     applyOpacity(sdfBorderColor(style, fill)));
}

void WidgetNode::paintWidgets(Node& widgetRoot, const glm::vec2 framebufferSize,
                              UIBatch& batch) {
    // Frame-boundary flush of the deferred context-menu opens (the queue is
    // filled from the right-click handler, which runs under the EventBus
    // lock and must not start widget subtrees — see onContextMenu). Flushed
    // BEFORE the traversal so a lazily-built popup joins the tree safely
    // (also flushed from onUpdate, which some loops gate off).
    flushDeferredContextMenus();

    const UIRect screen{0.0f, 0.0f, framebufferSize.x, framebufferSize.y};

    if (auto* rootWidget = dynamic_cast<WidgetNode*>(&widgetRoot)) {
        rootWidget->layout(screen);
        if (rootWidget->visible) {
            rootWidget->paintOpacity_ =
                std::clamp(rootWidget->opacity, 0.0f, 1.0f);
            // UI-5 layering rule: the paint root never renders in the popup
            // layer (popups are descendants — scene roots are plain panels).
            if (!rootWidget->isPopupLayer())
                rootWidget->onPaint(batch);
        }
        paintWidgetChildren(*rootWidget, rootWidget->rect, batch,
                            rootWidget->paintOpacity_, /*popupLayer=*/false);
        // POPUP PASS: after every normal widget, open popups/dialogs paint
        // (tree order; a popup's subtree paints inline, nested popups
        // included). This is what makes dropdowns/context menus/dialogs
        // render above everything painted before them.
        paintPopupLayer(*rootWidget, rootWidget->rect, batch, rootWidget->paintOpacity_);
        return;
    }
    paintWidgetChildren(widgetRoot, screen, batch, 1.0f, /*popupLayer=*/false);
    paintPopupLayer(widgetRoot, screen, batch, 1.0f);
}

/// Recursive helper: lays out the direct widget children of `node` against
/// `parentRect`, paints them, then descends. Non-widget containers are
/// traversed transparently so widgets nested inside plain nodes still paint
/// (laid out against the nearest ancestor widget's rect).
///
/// LayoutGroups are skipped for the per-child re-layout: they position their
/// children themselves inside their own layout pass (child anchors are
/// ignored), and re-running the anchor layout here would clobber the
/// arranged rects.
///
/// `parentOpacity` accumulates the ancestors' opacity (UI-3): each widget's
/// effective opacity is its own clamped opacity times the parent's.
///
/// `popupLayer` selects the pass mode (UI-5 layering rule): in the MAIN pass
/// (false) popup subtrees (isPopupLayer) are skipped entirely — they paint
/// later, in paintPopupLayer; in the POPUP pass (true) everything paints
/// inline in tree order (a popup hosted inside another popup paints with its
/// host).
void WidgetNode::paintWidgetChildren(Node& node, const UIRect& parentRect, UIBatch& batch,
                                     const float parentOpacity, const bool popupLayer) {
    const auto* nodeWidget = dynamic_cast<const WidgetNode*>(&node);
    const bool parentArrangesChildren = nodeWidget != nullptr && nodeWidget->positionsChildren();

    node.forEachChild(
        [&](Node& child) {
            if (auto* widget = dynamic_cast<WidgetNode*>(&child)) {
                // Widgets laid out by an ancestor's layout() pass are already
                // correct; re-running is idempotent and covers widgets whose
                // ancestors skip layout (non-widget containers).
                if (!parentArrangesChildren)
                    widget->layout(parentRect);
                if (!popupLayer && widget->isPopupLayer())
                    return; // painted by the popup pass, after everything else
                if (!widget->visible)
                    return; // hidden widget: nothing paints and the subtree
                            // hides with it (a closed Dialog's content panel)
                widget->paintOpacity_ =
                    parentOpacity * std::clamp(widget->opacity, 0.0f, 1.0f);
                widget->onPaint(batch);
                paintWidgetChildren(*widget, widget->rect, batch, widget->paintOpacity_,
                                    popupLayer);
            } else {
                paintWidgetChildren(child, parentRect, batch, parentOpacity, popupLayer);
            }
        },
        /*recursive=*/false);
}

/// The popup pass (UI-5): tree-order walk that paints every visible
/// isPopupLayer() subtree AFTER all normal widgets. Descends through normal
/// widgets (and plain nodes) to find popups anywhere in the tree; a popup
/// found here paints with its full subtree (nested popups inline) and the
/// walk does not descend past it.
void WidgetNode::paintPopupLayer(Node& node, const UIRect& parentRect, UIBatch& batch,
                                 const float parentOpacity) {
    const auto* nodeWidget = dynamic_cast<const WidgetNode*>(&node);
    const bool parentArrangesChildren = nodeWidget != nullptr && nodeWidget->positionsChildren();

    node.forEachChild(
        [&](Node& child) {
            if (auto* widget = dynamic_cast<WidgetNode*>(&child)) {
                if (!parentArrangesChildren)
                    widget->layout(parentRect);
                if (widget->isPopupLayer()) {
                    if (widget->visible) {
                        widget->paintOpacity_ =
                            parentOpacity * std::clamp(widget->opacity, 0.0f, 1.0f);
                        widget->onPaint(batch);
                        paintWidgetChildren(*widget, widget->rect, batch,
                                            widget->paintOpacity_, /*popupLayer=*/true);
                    }
                    return; // subtree handled; nothing further to find inside
                }
                paintPopupLayer(*widget, widget->rect, batch, widget->paintOpacity_);
            } else {
                paintPopupLayer(child, parentRect, batch, parentOpacity);
            }
        },
        /*recursive=*/false);
}

void Panel::onPaint(UIBatch& batch) {
    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());
    if (!style.texturePath.empty()) {
        // Nine-slice: the batch resolves the texture (pixel size + a
        // descriptor); an unavailable texture (missing asset, headless sink)
        // falls through to the SDF rounded rect.
        const glm::vec2 texSize = batch.textureSize(style.texturePath);
        if (texSize.x > 0.0f && texSize.y > 0.0f) {
            const glm::vec4 fill = displayedBackground(style);
            const glm::vec4 insets = WidgetStyle::isSet(style.sliceInsets)
                ? style.sliceInsets
                : glm::vec4(12.0f, 12.0f, 12.0f, 12.0f);
            std::vector<UIVertex> quads;
            const NineSliceBrush brush{style.texturePath, insets};
            brush.appendQuads(rect, texSize, applyOpacity(fill), quads);
            for (size_t i = 0; i + 5 < quads.size(); i += 6)
                batch.addTextureQuad(style.texturePath,
                                     {quads[i], quads[i + 1], quads[i + 2], quads[i + 3],
                                      quads[i + 4], quads[i + 5]});
            return;
        }
    }
    WidgetNode::onPaint(batch);
}

void Button::onPaint(UIBatch& batch) {
    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());
    const glm::vec4 fill = displayedBackground(style);
    const glm::vec4 border = applyOpacity(sdfBorderColor(style, fill));
    const glm::vec4 shape = sdfShape(rect, style);
    // Ring quad (masked to the border band by the SDF shader; the ring color
    // is the quad's own color), then the fill inset by the border width with
    // the correspondingly smaller radius.
    batch.addSdfRect(rect, border, shape, border, /*ringOnly=*/true);
    const float bw = shape.w;
    if (bw > 0.0f && rect.width > bw * 2.0f && rect.height > bw * 2.0f) {
        const UIRect inner{rect.x + bw, rect.y + bw, rect.width - bw * 2.0f,
                           rect.height - bw * 2.0f};
        const WidgetStyle innerStyle = [&] {
            WidgetStyle s = style;
            s.cornerRadius = std::max(0.0f, shape.z - bw);
            s.borderWidth = 0.0f;
            return s;
        }();
        batch.addSdfRect(inner, applyOpacity(fill), sdfShape(inner, innerStyle), border);
    } else {
        batch.addSdfRect(rect, applyOpacity(fill), shape, border);
    }
}

WidgetStyle Button::defaultStyle() const {
    WidgetStyle style;
    style.background = normalColor;
    style.backgroundHover = hoverColor;
    style.backgroundPressed = pressedColor;
    style.backgroundFocused = hoverColor; // focused reads as hovered (updateColor parity)
    style.borderWidth = 2.0f;             // the stock ring (SDF-shaped since UI-3)
    return style;
}

void CheckBox::onPaint(UIBatch& batch) {
    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());
    // The checked box fill is the style's accent; unchecked paints the (fade
    // aware) state background (themed hover/press states apply while
    // unchecked).
    const glm::vec4 fill =
        checked ? style.accent : displayedBackground(style);
    const glm::vec4 shape = sdfShape(rect, style);
    batch.addSdfRect(rect, applyOpacity(fill), shape,
                     applyOpacity(sdfBorderColor(style, fill)));
    if (!checked)
        return;
    // Inner check mark, inset ~25% from the box edges, in the style's text
    // color.
    const float insetX = rect.width * 0.25f;
    const float insetY = rect.height * 0.25f;
    const UIRect markRect{rect.x + insetX, rect.y + insetY, rect.width - insetX * 2.0f,
                          rect.height - insetY * 2.0f};
    batch.addSdfRect(markRect, applyOpacity(style.text), sdfShape(markRect, style),
                     glm::vec4(0.0f));
}

WidgetStyle CheckBox::defaultStyle() const {
    WidgetStyle style;
    style.background = uncheckedColor;
    style.accent = checkedColor;
    style.text = {0.94f, 0.96f, 0.98f, 1.0f}; // the check-mark quad (was hardcoded)
    return style;
}

void Slider::onPaint(UIBatch& batch) {
    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());
    const glm::vec4 shape = sdfShape(rect, style);
    const glm::vec4 track = displayedBackground(style);

    // Track: the (fade aware) state background (themed hover/press apply;
    // the member default leaves them unset so the stock look has no state
    // reaction).
    batch.addSdfRect(rect, applyOpacity(track), shape,
                     applyOpacity(sdfBorderColor(style, track)));

    const float fillWidth = rect.width * value;
    if (fillWidth > 0.0f) {
        const UIRect fillRect{rect.x, rect.y, fillWidth, rect.height};
        batch.addSdfRect(fillRect, applyOpacity(style.accent), sdfShape(fillRect, style),
                         glm::vec4(0.0f));
    }

    // Thumb: a half-height square centered on the fill's leading edge, in the
    // style's text color.
    const float thumbWidth = std::max(8.0f, rect.height * 0.5f);
    if (rect.width > thumbWidth) {
        const float thumbX = std::clamp(rect.x + fillWidth - thumbWidth * 0.5f, rect.x,
                                        rect.x + rect.width - thumbWidth);
        const UIRect thumbRect{thumbX, rect.y, thumbWidth, rect.height};
        batch.addSdfRect(thumbRect, applyOpacity(style.text), sdfShape(thumbRect, style),
                         glm::vec4(0.0f));
    }
}

WidgetStyle Slider::defaultStyle() const {
    WidgetStyle style;
    style.background = trackColor;
    style.accent = fillColor;
    style.text = {0.92f, 0.94f, 0.97f, 1.0f}; // the thumb quad (was hardcoded)
    return style;
}

void ProgressBar::onPaint(UIBatch& batch) {
    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());
    batch.addSdfRect(rect, applyOpacity(style.background), sdfShape(rect, style),
                     glm::vec4(0.0f)); // the track (member `color` fallback)
    const float fillWidth = rect.width * value;
    if (fillWidth > 0.0f) {
        const UIRect fillRect{rect.x, rect.y, fillWidth, rect.height};
        batch.addSdfRect(fillRect, applyOpacity(style.accent), sdfShape(fillRect, style),
                         glm::vec4(0.0f));
    }
}

WidgetStyle ProgressBar::defaultStyle() const {
    WidgetStyle style;
    style.background = color;
    style.accent = fillColor;
    return style;
}

void Label::onPaint(UIBatch& batch) {
    Font* usedFont = font.get();
    if (usedFont == nullptr)
        usedFont = batch.font(); // the batch's default font (null headless)
    if (usedFont == nullptr || !usedFont->valid() || text.empty())
        return;
    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());
    const float scale = style.fontSize / usedFont->pixelHeight();
    batch.addText(*usedFont, text, {rect.x, rect.y}, applyOpacity(style.text), scale);
}

WidgetStyle Label::defaultStyle() const {
    WidgetStyle style;
    style.text = textColor;
    style.fontSize = fontSize;
    return style;
}

glm::vec2 Label::preferredSize() const {
    const Font* usedFont = font.get();
    if (usedFont == nullptr || !usedFont->valid() || text.empty())
        return WidgetNode::preferredSize(); // no measurable font: offsets size
    // Themed sizing: the resolved fontSize (override -> theme -> member).
    const float fontSize = resolvedStyle(UIRenderer::get().theme()).fontSize;
    const float scale = fontSize / usedFont->pixelHeight();
    return {usedFont->textWidth(text, scale), fontSize};
}

// -- Button ---------------------------------------------------------------------

void Button::onStart() {
    WidgetNode::onStart();
    focusable = true;
    updateColor();
}

void Button::onMouseDown(glm::vec2) {
    pressed = true;
    updateColor();
}

void Button::onMouseUp(glm::vec2) {
    const bool wasPressed = pressed;
    pressed = false;
    updateColor();
    if (wasPressed && hovered)
        emitSignal("pressed");
}

void Button::onFocusChanged() {
    updateColor();
}

void Button::accept() {
    emitSignal("pressed");
}

void Button::updateColor() {
    color = pressed ? pressedColor : (hovered ? hoverColor
                                              : (focused ? hoverColor : normalColor));
}

// -- CheckBox ---------------------------------------------------------------------

void CheckBox::onStart() {
    WidgetNode::onStart();
    focusable = true;
    syncColor();
}

void CheckBox::onMouseUp(glm::vec2) {
    checked = !checked;
    syncColor();
    emitSignal("toggled");
}

void CheckBox::accept() {
    checked = !checked;
    syncColor();
    emitSignal("toggled");
}

void CheckBox::syncColor() {
    color = checked ? checkedColor : uncheckedColor;
}

// -- Slider ------------------------------------------------------------------------

void Slider::onStart() {
    WidgetNode::onStart();
    focusable = true;
    sliderMoved_ = EventBus::get().subscribe<MouseMoved>(
        [this](const MouseMoved& e) {
            if (dragging_ && pressed)
                setValue(valueAtPoint({static_cast<float>(e.x), static_cast<float>(e.y)}));
            return false;
        });
}

void Slider::onDestroy() {
    sliderMoved_.unsubscribe();
    WidgetNode::onDestroy();
}

void Slider::onMouseDown(glm::vec2 point) {
    pressed = true;
    dragging_ = true;
    setValue(valueAtPoint(point));
}

void Slider::onMouseUp(glm::vec2) {
    // The value stays where the last drag position left it.
    dragging_ = false;
    pressed = false;
}

void Slider::setValue(float newValue, bool emit) {
    value = std::clamp(newValue, 0.0f, 1.0f);
    if (emit)
        emitSignal("value_changed");
}

float Slider::valueAtPoint(glm::vec2 point) const {
    if (rect.width <= 0.0f)
        return value;
    return std::clamp((point.x - rect.x) / rect.width, 0.0f, 1.0f);
}

} // namespace vlk
