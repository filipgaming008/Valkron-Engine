// UI-4 TextInput: the editing state machine (caret/selection/clipboard),
// its EventBus wiring (TextTyped + KeyPressed + mouse), the paint path
// (SDF background + glyph run + plain selection/caret quads) and the
// VLK_UI_TEXTINPUT_DEBUG sandbox verification driver.
#include "vlk/UI/Widget.hpp"

#include "vlk/Core/EngineContext.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Event/EngineEvents.hpp"
#include "vlk/Event/EventBus.hpp"
#include "vlk/UI/UIRenderer.hpp"
#include "vlk/Window/Window.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace vlk {

namespace {

// GLFW key codes + modifier bits, as plain constants (GLFW use itself stays
// confined to Window.cpp; these mirror glfw3.h — same values KeyNames.cpp
// encodes).
constexpr KeyCode kKeyEnter = 257;      // GLFW_KEY_ENTER
constexpr KeyCode kKeyBackspace = 259;  // GLFW_KEY_BACKSPACE
constexpr KeyCode kKeyDelete = 261;     // GLFW_KEY_DELETE
constexpr KeyCode kKeyRight = 262;      // GLFW_KEY_RIGHT
constexpr KeyCode kKeyLeft = 263;       // GLFW_KEY_LEFT
constexpr KeyCode kKeyHome = 268;       // GLFW_KEY_HOME
constexpr KeyCode kKeyEnd = 269;        // GLFW_KEY_END
constexpr KeyCode kKeyKpEnter = 335;    // GLFW_KEY_KP_ENTER
constexpr KeyModifier kModShift = 0x0001;   // GLFW_MOD_SHIFT
constexpr KeyModifier kModControl = 0x0002; // GLFW_MOD_CONTROL

// Caret blink: 2 Hz — 0.25 s on, 0.25 s off.
constexpr double kBlinkPeriod = 0.5;

/// Debug-hook gate (see the TextInput class comment in Widget.hpp).
bool textInputDebugEnabled() {
    static const bool on = std::getenv("VLK_UI_TEXTINPUT_DEBUG") != nullptr;
    return on;
}

/// Monotonic seconds (double-click timing, the blink fallback clock, the
/// debug driver's pacing).
double steadySeconds() {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

/// UTF-8 encodes one codepoint (out of range / surrogates are dropped).
void appendUtf8(std::string& out, uint32_t codepoint) {
    if (codepoint > 0x10FFFF || (codepoint >= 0xD800 && codepoint <= 0xDFFF))
        return;
    if (codepoint < 0x80) {
        out.push_back(static_cast<char>(codepoint));
    } else if (codepoint < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else if (codepoint < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    }
}

/// Advances/retreats a byte index past UTF-8 continuation bytes.
size_t utf8Next(std::string_view text, size_t index) {
    if (index >= text.size())
        return text.size();
    ++index;
    while (index < text.size() && (text[index] & 0xC0) == 0x80)
        ++index;
    return index;
}

size_t utf8Prev(std::string_view text, size_t index) {
    if (index == 0)
        return 0;
    --index;
    while (index > 0 && (text[index] & 0xC0) == 0x80)
        --index;
    return index;
}

/// Byte length of the UTF-8 sequence led by `lead` (0 = invalid).
size_t utf8SequenceLength(const unsigned char lead) {
    if (lead < 0x80)
        return 1;
    if ((lead & 0xE0) == 0xC0)
        return 2;
    if ((lead & 0xF0) == 0xE0)
        return 3;
    if ((lead & 0xF8) == 0xF0)
        return 4;
    return 0;
}

// -- Clipboard --------------------------------------------------------------
//
// Through the Window facade while a frame context with a window exists;
// otherwise a process-local string stands in (headless: no GLFW window —
// tests round-trip through the stub).

std::string& clipboardStub() {
    static std::string stub;
    return stub;
}

std::string clipboardGet() {
    if (const EngineContext* ctx = currentContext(); ctx != nullptr && ctx->window != nullptr)
        return ctx->window->getClipboard();
    return clipboardStub();
}

void clipboardSet(std::string text) {
    if (const EngineContext* ctx = currentContext(); ctx != nullptr && ctx->window != nullptr) {
        ctx->window->setClipboard(text);
        return;
    }
    clipboardStub() = std::move(text);
}

/// Env-gated state log (VLK_UI_TEXTINPUT_DEBUG): text/caret/selection after
/// each editing operation.
void debugStateLog(const TextInput* widget, const std::string_view what) {
    if (!textInputDebugEnabled())
        return;
    VLK_LOG_INFO("UI4: [{}] {} text='{}' caret={} sel=[{}, {})",
                 widget->name(), what, widget->displayText(), widget->caretIndex(),
                 widget->selectionBegin(), widget->selectionEnd());
}

/// The sandbox verification driver's per-frame tick — defined at the bottom
/// of this file (see the driver section).
void driverTick();

} // namespace

// -- Editing state machine -----------------------------------------------------

std::string TextInput::displayText() const {
    if (!password)
        return text;
    // One mask glyph per BYTE keeps the display string the same length as
    // the text (caret/selection math maps 1:1; ASCII-exact, and the Font
    // only bakes ASCII anyway).
    return std::string(text.size(), '*');
}

void TextInput::insert(std::string_view inserted) {
    const std::string before = text;
    if (hasSelection()) {
        const size_t begin = selectionBegin();
        text.erase(begin, selectionEnd() - begin);
        caret_ = anchor_ = begin;
    }

    // Clamp to max_length (bytes), never splitting a UTF-8 sequence: whole
    // codepoints are taken while they fit.
    size_t allowed = 0;
    if (max_length >= 0) {
        const size_t room = static_cast<size_t>(
            std::max(0, max_length - static_cast<int>(text.size())));
        while (allowed < inserted.size()) {
            const size_t len = utf8SequenceLength(static_cast<unsigned char>(inserted[allowed]));
            if (len == 0 || allowed + len > inserted.size() || allowed + len > room)
                break;
            allowed += len;
        }
    } else {
        allowed = inserted.size();
    }
    if (allowed > 0) {
        text.insert(caret_, inserted.substr(0, allowed));
        caret_ += allowed;
        anchor_ = caret_;
    }
    if (text != before)
        emitTextChanged();
}

void TextInput::backspace() {
    const std::string before = text;
    if (hasSelection()) {
        const size_t begin = selectionBegin();
        text.erase(begin, selectionEnd() - begin);
        caret_ = anchor_ = begin;
    } else if (caret_ > 0) {
        const size_t prev = utf8Prev(text, caret_);
        text.erase(prev, caret_ - prev);
        caret_ = anchor_ = prev;
    }
    if (text != before)
        emitTextChanged();
}

void TextInput::del() {
    const std::string before = text;
    if (hasSelection()) {
        const size_t begin = selectionBegin();
        text.erase(begin, selectionEnd() - begin);
        caret_ = anchor_ = begin;
    } else if (caret_ < text.size()) {
        const size_t next = utf8Next(text, caret_);
        text.erase(caret_, next - caret_);
        anchor_ = caret_;
    }
    if (text != before)
        emitTextChanged();
}

void TextInput::moveCaretTo(size_t byteIndex, bool extendSelection) {
    byteIndex = std::clamp(byteIndex, size_t{0}, text.size());
    while (byteIndex > 0 && byteIndex < text.size() && (text[byteIndex] & 0xC0) == 0x80)
        --byteIndex; // land on a lead byte, never a continuation
    caret_ = byteIndex;
    if (!extendSelection)
        anchor_ = caret_;
}

void TextInput::moveLeft(bool extendSelection) {
    moveCaretTo(utf8Prev(text, caret_), extendSelection);
}

void TextInput::moveRight(bool extendSelection) {
    moveCaretTo(utf8Next(text, caret_), extendSelection);
}

void TextInput::moveHome(bool extendSelection) {
    moveCaretTo(0, extendSelection);
}

void TextInput::moveEnd(bool extendSelection) {
    moveCaretTo(text.size(), extendSelection);
}

void TextInput::selectAll() {
    anchor_ = 0;
    caret_ = text.size();
    debugStateLog(this, "select_all");
}

void TextInput::clearSelection() {
    anchor_ = caret_;
}

void TextInput::copyToClipboard() const {
    if (!hasSelection())
        return;
    clipboardSet(selectedText());
    if (textInputDebugEnabled())
        VLK_LOG_INFO("UI4: [{}] copy clipboard='{}'", name(), clipboardGet());
}

void TextInput::cutToClipboard() {
    if (!hasSelection())
        return;
    copyToClipboard();
    backspace(); // erases the selection, emits text_changed
    debugStateLog(this, "cut");
}

void TextInput::pasteFromClipboard() {
    const std::string clipped = clipboardGet();
    if (clipped.empty())
        return;
    insert(clipped);
    debugStateLog(this, "paste");
}

void TextInput::emitTextChanged() {
    debugStateLog(this, "text_changed");
    emitSignal("text_changed");
}

// -- Key / text events ------------------------------------------------------------

bool TextInput::handleKeyPressed(const KeyCode code, const KeyModifier modifiers) {
    if (!focused || !visible)
        return false;

    if ((modifiers & kModControl) != 0) {
        switch (code) { // GLFW letter codes == ASCII uppercase
            case 'A': selectAll(); return true;
            case 'C': copyToClipboard(); return true;
            case 'X': cutToClipboard(); return true;
            case 'V': pasteFromClipboard(); return true;
            default: return false;
        }
    }

    switch (code) {
        case kKeyLeft:
            if ((modifiers & kModShift) != 0)
                moveLeft(true);
            else if (hasSelection())
                moveCaretTo(selectionBegin()); // plain Left: jump to the begin end
            else
                moveLeft(false);
            return true;
        case kKeyRight:
            if ((modifiers & kModShift) != 0)
                moveRight(true);
            else if (hasSelection())
                moveCaretTo(selectionEnd());
            else
                moveRight(false);
            return true;
        case kKeyHome: moveHome((modifiers & kModShift) != 0); return true;
        case kKeyEnd: moveEnd((modifiers & kModShift) != 0); return true;
        case kKeyBackspace: backspace(); return true;
        case kKeyDelete: del(); return true;
        case kKeyEnter:
        case kKeyKpEnter:
            clearSelection();
            if (textInputDebugEnabled())
                VLK_LOG_INFO("UI4: [{}] submitted text='{}'", name(), displayText());
            emitSignal("submitted");
            return true;
        default:
            return false;
    }
}

void TextInput::handleTextTyped(const uint32_t codepoint) {
    if (!focused || !visible)
        return;
    std::string utf8;
    appendUtf8(utf8, codepoint);
    if (!utf8.empty())
        insert(utf8);
}

// -- Mouse ------------------------------------------------------------------------

void TextInput::onMouseDown(const glm::vec2 point) {
    pressed = true;
    takeFocus();

    const double now = steadySeconds();
    const bool doubleClick =
        now - lastClickTime_ < 0.35 && std::abs(point.x - lastClickX_) < 4.0f;
    lastClickTime_ = now;
    lastClickX_ = point.x;

    if (doubleClick) {
        // Word selection: expand around the clicked byte to the nearest
        // non-word boundaries (space-delimited; the Font bakes ASCII).
        const size_t index = caretAtX(point.x);
        const size_t size = text.size();
        size_t begin = index;
        while (begin > 0 && begin - 1 < size && text[begin - 1] != ' ')
            --begin;
        size_t end = index;
        while (end < size && text[end] != ' ')
            ++end;
        anchor_ = begin;
        moveCaretTo(end, /*extendSelection=*/true);
        debugStateLog(this, "word_select");
    } else {
        moveCaretTo(caretAtX(point.x));
        anchor_ = caret_; // press anchors the drag selection
    }
    dragging_ = true;
}

void TextInput::onFocusChanged() {
    // A selection is focus-bound: losing focus collapses it.
    if (!focused && hasSelection())
        clearSelection();
}

void TextInput::takeFocus() {
    if (Node* treeRoot = root()) {
        treeRoot->forEachChild(
            [&](Node& node) {
                if (auto* widget = dynamic_cast<WidgetNode*>(&node);
                    widget != nullptr && widget != this && widget->focused)
                    widget->setFocused(false);
            },
            /*recursive=*/true);
    }
    if (!focused)
        setFocused(true);
}

// -- Lifecycle & wiring -------------------------------------------------------------

void TextInput::onStart() {
    auto* self = this;

    // Subscribed BEFORE the base click routing (WidgetNode::onStart): the
    // base consumes clicks and passes the rect center, while TextInput needs
    // the real cursor position for caret mapping. Ours run first and consume
    // clicks on this widget; the base handlers still see everything else.
    mouseMoved_ = EventBus::get().subscribe<MouseMoved>(
        [self](const MouseMoved& e) {
            self->lastCursorPosition_ = {static_cast<float>(e.x), static_cast<float>(e.y)};
            if (self->dragging_ && self->pressed)
                self->moveCaretTo(self->caretAtX(self->lastCursorPosition_.x),
                                  /*extendSelection=*/true);
            return false;
        });
    mousePressed_ = EventBus::get().subscribe<MouseButtonPressed>(
        [self](const MouseButtonPressed& e) {
            if (e.button != 0 || !self->visible || !self->hovered)
                return false;
            self->onMouseDown(self->lastCursorPosition_);
            return true; // consumed: widgets behind don't react
        });
    mouseReleased_ = EventBus::get().subscribe<MouseButtonReleased>(
        [self](const MouseButtonReleased& e) {
            if (e.button == 0)
                self->dragging_ = false;
            return false; // the base routing clears `pressed`
        });
    keyPressed_ = EventBus::get().subscribe<KeyPressed>(
        [self](const KeyPressed& e) {
            return self->handleKeyPressed(e.code, e.modifiers);
        });
    textTyped_ = EventBus::get().subscribe<TextTyped>(
        [self](const TextTyped& e) {
            self->handleTextTyped(e.codepoint);
            return self->focused && self->visible; // consumed while focused
        });

    WidgetNode::onStart();
    focusable = true;
    signal("text_changed"); // ensure both exist so emitSignal is never a no-op
    signal("submitted");
}

void TextInput::onDestroy() {
    keyPressed_.unsubscribe();
    textTyped_.unsubscribe();
    mouseMoved_.unsubscribe();
    mousePressed_.unsubscribe();
    mouseReleased_.unsubscribe();
    WidgetNode::onDestroy();
}

// -- Sizing & painting -----------------------------------------------------------

WidgetStyle TextInput::defaultStyle() const {
    WidgetStyle style;
    style.background = {0.16f, 0.17f, 0.21f, 1.0f};  // darker inset field
    style.backgroundFocused = {0.19f, 0.21f, 0.26f, 1.0f};
    style.text = {0.92f, 0.94f, 0.97f, 1.0f};
    style.accent = {0.31f, 0.60f, 0.93f, 1.0f}; // selection highlight + caret bar
    style.cornerRadius = 4.0f;
    style.borderWidth = 1.0f;
    return style;
}

const Font* TextInput::effectiveFont() const {
    if (font)
        return font.get();
    return lastPaintFont_;
}

float TextInput::displayOffsetX(const size_t byteIndex) const {
    const Font* usedFont = effectiveFont();
    if (usedFont == nullptr || !usedFont->valid())
        return 0.0f;
    const float scale =
        resolvedStyle(UIRenderer::get().theme()).fontSize / usedFont->pixelHeight();
    const std::string shown = displayText();
    float x = 0.0f;
    for (size_t i = 0; i < shown.size() && i < byteIndex; ++i)
        x += usedFont->glyphMetrics(shown[i]).xadvance * scale;
    return x;
}

size_t TextInput::caretAtX(const float x) const {
    const Font* usedFont = effectiveFont();
    if (usedFont == nullptr || !usedFont->valid())
        return text.size();
    const float scale =
        resolvedStyle(UIRenderer::get().theme()).fontSize / usedFont->pixelHeight();
    const std::string shown = displayText();
    const float relative = x - (rect.x + textPaddingX_);

    // Glyph width walk: the caret lands after a glyph once the cursor passes
    // the glyph's midpoint.
    float accumulated = 0.0f;
    size_t index = 0;
    while (index < shown.size()) {
        const float width = usedFont->glyphMetrics(shown[index]).xadvance * scale;
        if (accumulated + width * 0.5f > relative)
            break;
        accumulated += width;
        index = utf8Next(shown, index);
    }
    return index;
}

glm::vec2 TextInput::preferredSize() const {
    const Font* usedFont = effectiveFont();
    if (usedFont == nullptr || !usedFont->valid())
        return WidgetNode::preferredSize();
    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());
    const float scale = style.fontSize / usedFont->pixelHeight();
    const std::string shown = text.empty() ? placeholder : displayText();
    return {usedFont->textWidth(shown, scale) + textPaddingX_ * 2.0f, style.fontSize * 1.6f};
}

double TextInput::blinkTime() const {
    // The frame context's monotonic time when the Application advances it;
    // otherwise paint-observed time (the frame context's frameTime is not
    // yet advanced — see the reported Application integration line).
    if (const EngineContext* ctx = currentContext();
        ctx != nullptr && ctx->frameTime > 0.0)
        return ctx->frameTime;
    return paintClock_;
}

void TextInput::onPaint(UIBatch& batch) {
    if (textInputDebugEnabled())
        driverTick(); // sandbox verification driver (env-gated, no-op otherwise)

    // Blink fallback clock: accumulate the observed paint-to-paint delta.
    const double stamp = steadySeconds();
    if (lastPaintStamp_ >= 0.0)
        paintClock_ += std::max(0.0, stamp - lastPaintStamp_);
    lastPaintStamp_ = stamp;

    // Background: the standard themed, fade-aware SDF path (the focused
    // state color applies through it).
    WidgetNode::onPaint(batch);

    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());
    Font* usedFont = font.get();
    if (usedFont == nullptr)
        usedFont = batch.font(); // the batch's default font (null headless)
    if (usedFont == nullptr || !usedFont->valid()) {
        usedFont = nullptr; // no text rendering available (headless, no font)
    } else {
        lastPaintFont_ = usedFont;
    }

    if (usedFont != nullptr) {
        const float scale = style.fontSize / usedFont->pixelHeight();
        const float textX = rect.x + textPaddingX_;
        const float textY = rect.y + std::max(0.0f, (rect.height - style.fontSize) * 0.5f);

        const std::string shown = displayText();
        if (text.empty() && !placeholder.empty()) {
            const glm::vec4 dim = {style.text.r, style.text.g, style.text.b,
                                   style.text.a * 0.4f};
            batch.addText(*usedFont, placeholder, {textX, textY}, applyOpacity(dim), scale);
        } else if (!shown.empty()) {
            batch.addText(*usedFont, shown, {textX, textY}, applyOpacity(style.text), scale);
        }

        // Selection highlight: one plain quad over the selected range
        // (decision documented in the class comment).
        if (hasSelection()) {
            const float x0 = textX + displayOffsetX(selectionBegin());
            const float x1 = textX + displayOffsetX(selectionEnd());
            const UIRect highlight{x0, rect.y, std::max(1.0f, x1 - x0), rect.height};
            batch.addRect(highlight,
                          applyOpacity({style.accent.r, style.accent.g, style.accent.b,
                                        style.accent.a * 0.35f}));
        }

        // Caret bar: 2 px, blinking at 2 Hz while focused.
        if (focused) {
            const double t = blinkTime();
            const bool on = std::fmod(t, kBlinkPeriod) < kBlinkPeriod * 0.5;
            if (textInputDebugEnabled() && static_cast<int>(on) != lastLoggedBlinkPhase_) {
                lastLoggedBlinkPhase_ = static_cast<int>(on);
                VLK_LOG_INFO("UI4: [{}] caret blink {} (t={:.3f})", name(), on ? "on" : "off",
                             t);
            }
            if (on) {
                const float cx = textX + displayOffsetX(caret_);
                batch.addRect({cx, rect.y, caretWidth_, rect.height},
                              applyOpacity(style.accent));
            }
        }
    }
}

// -- Sandbox verification driver (temporary, UI-4) ------------------------------------
//
// With VLK_UI_TEXTINPUT_DEBUG set, the FIRST TextInput that starts arms a
// scripted driver that exercises a demo pair of fields ("demo-name" and
// "demo-pass" in ui_demo.scene) through the SAME EventBus path the window
// uses: every step is POSTed (synthetic MouseMoved/MouseButtonPressed/
// KeyPressed/TextTyped events) and flushed by the app loop's dispatch(), so
// the log proves the real event -> widget routing (focus, caret mapping,
// editing ops, clipboard, masking, submitted signal, caret blink). Steps pace
// 0.4 s apart, driven from onPaint (which runs even while the transport is
// stopped). Inert without the env var.

namespace {

struct DriverStep {
    enum class Kind { Click, DoubleClick, Type, Key, Finish } kind = Kind::Finish;
    std::string target = {}; // node name (Click/DoubleClick) or text (Type)
    KeyCode key = 0;
    KeyModifier mods = 0;
};

struct DriverState {
    bool armed = false;
    size_t step = 0;
    double nextAt = 0.0;
    std::vector<DriverStep> script;
};

DriverState& driverState() {
    static DriverState state;
    return state;
}

const TextInput* driverField(const std::string& name) {
    const EngineContext* ctx = currentContext();
    if (ctx == nullptr || ctx->sceneRoot == nullptr)
        return nullptr;
    return dynamic_cast<const TextInput*>(ctx->sceneRoot->findChild(name, true));
}

void driverPostClick(const glm::vec2& point) {
    auto& bus = EventBus::get();
    bus.post(MouseMoved{0, point.x, point.y, 0.0, 0.0});
    bus.post(MouseButtonPressed{0, 0, 0});
    bus.post(MouseButtonReleased{0, 0, 0});
}

void driverPostType(std::string_view ascii) {
    auto& bus = EventBus::get();
    for (const char c : ascii)
        bus.post(TextTyped{0, static_cast<uint32_t>(static_cast<unsigned char>(c))});
}

void driverPostKey(const KeyCode key, const KeyModifier mods = 0) {
    EventBus::get().post(KeyPressed{0, key, mods, false});
}

void driverTick() {
    DriverState& d = driverState();
    if (!d.armed) {
        d.armed = true;
        d.nextAt = steadySeconds() + 2.0; // let the app finish booting
        d.script = {
            {DriverStep::Kind::Click, "demo-name"},
            {DriverStep::Kind::Type, "Valk"},
            {DriverStep::Kind::Key, {}, kKeyLeft},
            {DriverStep::Kind::Key, {}, kKeyLeft},
            {DriverStep::Kind::Type, "X"},
            {DriverStep::Kind::Key, {}, kKeyBackspace},
            {DriverStep::Kind::Key, {}, kKeyEnd},
            {DriverStep::Kind::Key, {}, kKeyEnter},       // -> submitted
            {DriverStep::Kind::Key, {}, 'A', kModControl},
            {DriverStep::Kind::Key, {}, 'C', kModControl}, // copy -> clipboard log
            {DriverStep::Kind::DoubleClick, "demo-name"},  // -> word_select log
            {DriverStep::Kind::Click, "demo-pass"},
            {DriverStep::Kind::Type, "secret"},            // -> masked logs
            {DriverStep::Kind::Key, {}, 'A', kModControl},
            {DriverStep::Kind::Key, {}, 'X', kModControl}, // cut -> empty
            {DriverStep::Kind::Key, {}, 'V', kModControl}, // paste back
            {DriverStep::Kind::Finish},
        };
        VLK_LOG_INFO("UI4: debug driver armed (VLK_UI_TEXTINPUT_DEBUG)");
    }

    const double now = steadySeconds();
    while (d.step < d.script.size() && now >= d.nextAt) {
        d.nextAt = now + 0.4;
        const DriverStep& step = d.script[d.step++];
        switch (step.kind) {
            case DriverStep::Kind::Click:
            case DriverStep::Kind::DoubleClick: {
                if (const TextInput* field = driverField(step.target); field != nullptr) {
                    VLK_LOG_INFO("UI4: driver step {}: {} '{}'", d.step - 1,
                                 step.kind == DriverStep::Kind::Click ? "click" : "double-click",
                                 step.target);
                    const glm::vec2 center = field->rect.center();
                    if (step.kind == DriverStep::Kind::DoubleClick) {
                        driverPostClick(center);
                        driverPostClick(center); // same-frame pair: a double click
                    } else {
                        driverPostClick(center);
                    }
                }
                break;
            }
            case DriverStep::Kind::Type:
                VLK_LOG_INFO("UI4: driver step {}: type '{}'", d.step - 1, step.target);
                driverPostType(step.target);
                break;
            case DriverStep::Kind::Key:
                VLK_LOG_INFO("UI4: driver step {}: key {} (mods {})", d.step - 1,
                             static_cast<int>(step.key), step.mods);
                driverPostKey(step.key, step.mods);
                break;
            case DriverStep::Kind::Finish: {
                const TextInput* name = driverField("demo-name");
                const TextInput* pass = driverField("demo-pass");
                if (name != nullptr)
                    VLK_LOG_INFO("UI4: final [demo-name] text='{}' caret={} sel=[{}, {})",
                                 name->displayText(), name->caretIndex(),
                                 name->selectionBegin(), name->selectionEnd());
                if (pass != nullptr)
                    VLK_LOG_INFO("UI4: final [demo-pass] text='{}' (masked) caret={}",
                                 pass->displayText(), pass->caretIndex());
                VLK_LOG_INFO("UI4: final clipboard='{}'", clipboardGet());
                VLK_LOG_INFO("UI4: driver complete");
                break;
            }
        }
    }
}

} // namespace

// -- Type registration ---------------------------------------------------------
// Registered from the UI module itself (static init runs wherever the engine
// library is linked), so scenes deserialize TextInputs without an explicit
// per-widget line in Application.cpp's registration list (documented
// deviation for UI-4; re-registration elsewhere is harmless — the registry
// warns and overwrites with an identical factory).
namespace {
const bool registeredTextInput = [] {
    registerNodeType<TextInput>();
    return true;
}();
}

} // namespace vlk
