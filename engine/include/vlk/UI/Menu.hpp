#pragma once

#include "vlk/UI/Widget.hpp"

#include <memory>
#include <string>
#include <vector>

namespace vlk {

class Font;

// UI-5 menu system: MenuItem (one row), MenuPopup (shared popup-list
// behavior), Menu (a menu-bar entry with a dropdown), MenuBar (the docked
// top bar), PopupMenu (right-click context menu) and Dialog (modal).
//
// LAYERING RULE (see WidgetNode's "Popups, modality + input capture" block):
// open popups render ABOVE every normal widget — paintWidgets runs the main
// pass (popup subtrees skipped) and then a popup pass that paints them last.
// CHOSEN MECHANISM: second traversal pass from the paint root, keyed on the
// isPopupLayer() virtual (not a separate layer list) — popups stay ordinary
// scene nodes wherever they are authored, and nested popups paint inline
// with their host in tree order.
//
// INPUT-CAPTURE CONTRACT: opening a popup/dialog pushes it onto the capture
// stack (WidgetNode::captureRoot). While it owns capture, widgets outside it
// freeze hover and consume clicks (menus close via onCaptureOutsideClick;
// dialogs block without closing); the popup itself subscribes BEFORE its
// base routing (the TextInput precedent) so outside clicks landing on empty
// space close it too. Keyboard: the popup takes focus on open (defocusing
// everything else — one focused widget per tree) and handles Esc/arrows/
// Enter while it is the capture root.
//
// SERIALIZATION: every class here is a scene node. A menu's items author as
// the Menu/PopupMenu's `children` array — the "nested items arrays" ride the
// standard serializer children support, so items are real nodes with real
// signals (connections wire "triggered" to slots like any node).

/// One row of a menu popup: label, optional right-aligned shortcut hint,
/// optional check zone, disabled state, and the "triggered" signal.
class VLK_API MenuItem final : public WidgetNode {
public:
    VLK_NODE_TYPE(MenuItem, "MenuItem")
    using WidgetNode::WidgetNode;

    std::string text;
    std::string shortcut;   ///< right-aligned hint (display only, e.g. "Ctrl+N")
    bool disabled = false;  ///< ignores triggers, paints dimmed
    bool checkable = false; ///< paints a leading check zone
    bool checked = false;   ///< toggled by trigger() when checkable
    /// Keyboard-navigation highlight, managed by the owning popup (mouse
    /// hover highlights independently). Not serialized.
    bool selected = false;

    /// Explicit font override; nullptr defers to UIBatch::font(). Not serialized.
    std::shared_ptr<Font> font;

    /// Fires "triggered" (toggling `checked` first when checkable). No-op
    /// while disabled. The mouse click path and the owning popup's Enter key
    /// both route here; the owning popup closes itself through this signal.
    void trigger();

    void onMouseUp(glm::vec2 point) override;
    void accept() override { trigger(); } // ui_accept on a focused item
    void onPaint(UIBatch& batch) override;
    /// Font-measured (label + shortcut + paddings) when a font is available,
    /// else the offsets span.
    glm::vec2 preferredSize() const override;

    void vlkSerializeProperties(Serializer& s) override {
        TransformNode::vlkSerializeProperties(s);
        vlkSerializeWidget(s);
        s.field("text", text);
        s.field("shortcut", shortcut);
        s.field("disabled", disabled);
        s.field("checkable", checkable);
        s.field("checked", checked);
    }

protected:
    WidgetStyle defaultStyle() const override;
    void onStart() override;
};

/// Shared popup-list behavior for Menu's dropdown and PopupMenu: a vertical
/// stack of MenuItem children laid out inside a computed popup rect, opened
/// and closed through the capture stack, navigated with Up/Down and fired
/// with Enter (Esc closes). Abstract base — not registered as a node type.
class VLK_API MenuPopup : public WidgetNode {
public:
    VLK_NODE_TYPE(MenuPopup, "MenuPopup")
    using WidgetNode::WidgetNode;

    bool isOpen() const { return open_; }
    /// Closes: pops the capture stack, hides the items, drops focus.
    void close();
    /// The MenuItem children, in child order.
    std::vector<MenuItem*> popupItems() const;
    int selectedIndex() const { return selected_; }
    MenuItem* selectedItem() const;

    /// Moves the keyboard selection by `delta` items (wrapping; disabled
    /// items are skipped) — the arrows' entry point.
    void navigate(int delta);
    /// Triggers the selected item (Enter's entry point); the item's
    /// "triggered" closes this popup. False when nothing is selectable.
    bool triggerSelected();
    /// Routes one key while this popup owns the capture (Esc/arrows/Enter).
    /// Public for headless tests; the EventBus subscription calls it.
    bool handlePopupKey(KeyCode code);

protected:
    /// Opens: pushes capture, takes focus (defocusing everything else),
    /// selects the first enabled item.
    virtual void openPopup();
    /// Closes (pops the capture, hides the items, drops focus). Virtual —
    /// PopupMenu extends it to hide its own widget too.
    virtual void closePopup();
    /// Wires an item's "triggered" to close this popup (called for the
    /// children at start and for items added later).
    void connectItem(MenuItem* item);
    /// Positions the MenuItem children stacked (with padding + spacing)
    /// inside `popupRect_`, filling its width.
    void layoutItems();

    bool open_ = false;
    int selected_ = -1;
    float popupPad_ = 4.0f;    ///< px inset around the item stack
    float itemSpacing_ = 2.0f; ///< px between items
    UIRect popupRect_;         ///< the popup area (absolute px; computed in layout)

    void onStart() override;
    void onDestroy() override;
    void onCaptureOutsideClick() override; // closes the popup

private:
    EventBus::Connection captureMouse_;
    EventBus::Connection keyPressed_;
};

/// A menu-bar entry: a labeled bar button whose MenuItem children drop down
/// as a popup directly below it while open. Sizes from its offsets (the bar
/// arranges its entries; the label paints with the batch font).
class VLK_API Menu final : public MenuPopup {
public:
    VLK_NODE_TYPE(Menu, "Menu")
    using MenuPopup::MenuPopup;

    std::string text = "Menu";

    /// Opens the dropdown below this entry (and takes the capture).
    void open() { openPopup(); }

    void onMouseUp(glm::vec2 point) override; // click toggles the dropdown
    /// While open the whole entry (bar button + dropdown) paints in the
    /// popup layer, so the dropdown renders above everything.
    bool isPopupLayer() const override { return open_; }
    /// The capture covers the bar button AND the hanging dropdown.
    bool captureContains(glm::vec2 point) const override;
    void onPaint(UIBatch& batch) override; // bar button + popup backdrop + label

    void vlkSerializeProperties(Serializer& s) override {
        TransformNode::vlkSerializeProperties(s);
        vlkSerializeWidget(s);
        s.field("text", text);
    }

protected:
    void arrangeChildren(const UIRect& contentRect) override;
    bool positionsChildren() const override { return true; }
    WidgetStyle defaultStyle() const override;
};

/// Horizontal bar of Menu entries, docked across the top of the screen root
/// by default (anchors 0,0,1,0, 36 px tall). Its Menu children are arranged
/// left-to-right, hugging their offsets width at full bar height — the
/// children's own anchors are ignored.
class VLK_API MenuBar final : public WidgetNode {
public:
    VLK_NODE_TYPE(MenuBar, "MenuBar")

    MenuBar() { dockTop(); }
    explicit MenuBar(std::string_view name) : WidgetNode(name) { dockTop(); }

    void onPaint(UIBatch& batch) override; // bar background + debug-driver hook

protected:
    void arrangeChildren(const UIRect& contentRect) override;
    bool positionsChildren() const override { return true; }
    /// Docks the top edge of the OUTERMOST widget's rect (the screen) —
    /// wherever in the tree the bar is authored.
    UIRect layoutParentRect(const UIRect& parentRect) const override;
    WidgetStyle defaultStyle() const override;

private:
    void dockTop() {
        anchors = {0.0f, 0.0f, 1.0f, 0.0f};
        offsets = {0.0f, 0.0f, 0.0f, 36.0f};
    }
};

/// A standalone popup list: opened at a screen position programmatically or
/// through any widget's right-click `contextMenu` property (which builds one
/// lazily from the property's labels). Closes on outside click, Esc, or an
/// item trigger.
class VLK_API PopupMenu final : public MenuPopup {
public:
    VLK_NODE_TYPE(PopupMenu, "PopupMenu")
    using MenuPopup::MenuPopup;

    /// Opens with the popup's top-left at `screenPoint`, self-sized to the
    /// items (offsets are recomputed relative to the parent widget's rect —
    /// popup rects are absolute screen-space).
    void open(glm::vec2 screenPoint);
    /// Adds a MenuItem child labeled `label` and wires it to close on
    /// trigger. The lazy `contextMenu` builder uses this; scene-authored
    /// items are plain children instead.
    MenuItem* addItem(std::string_view label);

    bool isPopupLayer() const override { return open_; }
    /// padding + widest item, padding + stacked item heights + gaps.
    glm::vec2 preferredSize() const override;
    void onPaint(UIBatch& batch) override; // backdrop + border (nothing while closed)

protected:
    void arrangeChildren(const UIRect& contentRect) override;
    /// Also hides the widget itself (a standalone PopupMenu has no
    /// always-visible chrome — unlike a Menu's bar button).
    void closePopup() override;
    bool positionsChildren() const override { return true; }
    WidgetStyle defaultStyle() const override;
};

/// Modal dialog: a full-screen dim overlay + a centered panel (title bar,
/// content child area, reserved button row) + open()/close(). While open it
/// owns the input capture: clicks behind are consumed and BLOCKED (the
/// dialog stays open — modality; Esc/confirm/cancel close it). Esc cancels,
/// Enter confirms. Scene wiring: slots "open"/"close"/"confirm"/"cancel" are
/// registered on start, so `connections` can drive the dialog from any
/// signal (e.g. a menu item's "triggered" or a button's "pressed").
class VLK_API Dialog final : public WidgetNode {
public:
    VLK_NODE_TYPE(Dialog, "Dialog")

    Dialog() { dockFullscreen(); }
    explicit Dialog(std::string_view name) : WidgetNode(name) { dockFullscreen(); }

    std::string title;
    float panelWidth = 420.0f;
    float panelHeight = 240.0f;
    float titleBarHeight = 36.0f;
    float buttonRowHeight = 52.0f;

    /// Explicit font override for the title; nullptr defers to UIBatch::font().
    std::shared_ptr<Font> font;

    /// The centered panel (absolute px; valid after layout).
    UIRect panelRect() const;
    /// Panel minus the title bar minus the button row — where the content
    /// children's anchors resolve.
    UIRect contentRect() const;
    /// The reserved strip along the panel's bottom edge (dialog buttons
    /// typically anchor into it).
    UIRect buttonRowRect() const;

    bool isOpen() const { return open_; }
    /// Shows the overlay, takes the capture + focus. Emits nothing.
    void open();
    /// Hides + releases the capture. Emits nothing (confirm/cancel emit).
    void close();
    /// Closes and emits "confirmed" (the Enter path).
    void confirm();
    /// Closes and emits "cancelled" (the Esc path).
    void cancel();

    bool isPopupLayer() const override { return open_; }
    /// Modality: outside clicks are consumed but the dialog STAYS open.
    bool closesOnOutsideClick() const override { return false; }
    /// The dim overlay spans the whole widget rect (full screen by default).
    bool captureContains(glm::vec2 point) const override { return hitTest(point); }
    void onPaint(UIBatch& batch) override;

    void vlkSerializeProperties(Serializer& s) override {
        TransformNode::vlkSerializeProperties(s);
        vlkSerializeWidget(s);
        s.field("title", title);
        s.field("panelWidth", panelWidth);
        s.field("panelHeight", panelHeight);
        s.field("titleBarHeight", titleBarHeight);
        s.field("buttonRowHeight", buttonRowHeight);
    }

protected:
    void arrangeChildren(const UIRect& contentRect) override;
    bool positionsChildren() const override { return true; }
    /// Spans the OUTERMOST widget's rect (the screen) — the dim overlay
    /// covers everything, wherever the dialog is authored.
    UIRect layoutParentRect(const UIRect& parentRect) const override;
    WidgetStyle defaultStyle() const override;
    void onStart() override;
    void onDestroy() override;
    void onCaptureOutsideClick() override {} // blocked: deliberately stays open

private:
    void dockFullscreen() {
        anchors = {0.0f, 0.0f, 1.0f, 1.0f};
        offsets = {0.0f, 0.0f, 0.0f, 0.0f};
        visible = false; // dialogs start closed
    }

    bool open_ = false;
    EventBus::Connection keyPressed_;
};

} // namespace vlk
