// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <string>
#include <vector>

#include <fmt/format.h>

#include "citra_switch/applets/swkbd_horizon.h"
#include "citra_switch/config.h"
#include "citra_switch/custom_layouts.h"
#include "citra_switch/layout_editor.h"
#include "citra_switch/overlay_menu.h"
#include "video_core/overlay.h"

namespace SwitchFrontend {

namespace {

using Clock = std::chrono::steady_clock;
namespace Btn = EditorButton;

constexpr float kTopAspect = 400.0f / 240.0f;
constexpr float kBottomAspect = 320.0f / 240.0f;
constexpr float kMinWidth = 48.0f;
constexpr float kSnapDistance = 12.0f;
constexpr float kHandleGrab = 36.0f;
constexpr float kScaleStep = 0.012f;
constexpr int kOpacityStep = 10;
constexpr int kMinOpacity = 10;

constexpr auto kRepeatDelay = std::chrono::milliseconds(320);
constexpr auto kRepeatInterval = std::chrono::milliseconds(28);

enum class Mode { Edit, Menu };
enum class DragKind { None, Move, Resize, Button };

enum class ToolbarButton { Aspect, Snap, Swap, Menu, Done, Count };
constexpr int kNumToolbarButtons = static_cast<int>(ToolbarButton::Count);

enum class MenuRow {
    Slot,
    Name,
    Orientation,
    Preset,
    Swap,
    TopOpacity,
    BottomOpacity,
    DrawnOnTop,
    CopyFrom,
    Reset,
    Aspect,
    Snap,
    Save,
    Discard,
    Count,
};
constexpr int kNumMenuRows = static_cast<int>(MenuRow::Count);

struct PxRect {
    float l, t, r, b;
    float Width() const {
        return r - l;
    }
    float Height() const {
        return b - t;
    }
};

struct Point {
    float x, y;
};

struct Drag {
    DragKind kind{DragKind::None};
    int screen{};
    int hx{};
    int hy{};
    Point grab{};
    PxRect start{};
    ToolbarButton button{};
};

struct Guide {
    bool vertical;
    float position; // Canvas pixels.
};

struct Editor {
    bool active{};
    Mode mode{Mode::Edit};
    int slot{};
    CustomLayout work;
    CustomLayout backup;
    int previous_layout_index{};
    int last_slot{};
    int selected{-1}; // 0 top, 1 bottom.
    bool lock_aspect{true};
    bool snapping{true};
    bool touching{};
    Drag drag;
    std::vector<Guide> guides;
    bool dirty{};
    int menu_row{};
    int preset_choice{};
    int copy_source{};
    bool reset_armed{};
    std::array<Clock::time_point, 4> repeat_started{};
    std::array<Clock::time_point, 4> repeat_last{};
};

Editor e;

CanvasSize Canvas() {
    return ReferenceCanvas(e.work.orientation);
}

u32 Rotation() {
    switch (e.work.orientation) {
    case LayoutOrientation::Portrait:
        return 270;
    case LayoutOrientation::PortraitFlipped:
        return 90;
    default:
        return 0;
    }
}

LayoutRect& ScreenRect(int screen) {
    return screen == 0 ? e.work.top : e.work.bottom;
}

float AspectOf(int screen) {
    return screen == 0 ? kTopAspect : kBottomAspect;
}

PxRect ToPx(const LayoutRect& r) {
    const CanvasSize c = Canvas();
    return {r.x * c.width, r.y * c.height, r.Right() * c.width, r.Bottom() * c.height};
}

LayoutRect FromPx(const PxRect& p) {
    const CanvasSize c = Canvas();
    return {p.l / c.width, p.t / c.height, (p.r - p.l) / c.width, (p.b - p.t) / c.height};
}

Point PanelToCanvas(float u, float v) {
    const CanvasSize c = Canvas();
    switch (Rotation()) {
    case 270:
        return {(1.0f - v) * c.width, u * c.height};
    case 90:
        return {v * c.width, (1.0f - u) * c.height};
    default:
        return {u * c.width, v * c.height};
    }
}

Point PanelDirectionToCanvas(float dx, float dy) {
    switch (Rotation()) {
    case 270:
        return {-dy, dx};
    case 90:
        return {dy, -dx};
    default:
        return {dx, dy};
    }
}

Point HandlePoint(const PxRect& r, int hx, int hy) {
    return {hx < 0 ? r.l : hx > 0 ? r.r : (r.l + r.r) / 2.0f,
            hy < 0 ? r.t : hy > 0 ? r.b : (r.t + r.b) / 2.0f};
}

std::array<int, 2> DrawOrder() {
    return e.work.top_on_top ? std::array<int, 2>{1, 0} : std::array<int, 2>{0, 1};
}

struct ToolbarRect {
    float x, y, w, h;
};

ToolbarRect ToolbarButtonRect(int index) {
    const CanvasSize c = Canvas();
    constexpr float width = 128.0f;
    constexpr float gap = 6.0f;
    constexpr float height = 54.0f;
    constexpr float margin = 10.0f;
    const float total = width * kNumToolbarButtons + gap * (kNumToolbarButtons - 1);
    return {(c.width - total) / 2.0f + static_cast<float>(index) * (width + gap), margin, width,
            height};
}

bool InToolbarButton(const Point& p, int index) {
    const ToolbarRect r = ToolbarButtonRect(index);
    return p.x >= r.x && p.x <= r.x + r.w && p.y >= r.y && p.y <= r.y + r.h;
}

void ApplyLive() {
    SetCustomLayout(e.slot, e.work);
    RequestLayoutUpdate();
    e.dirty = true;
}

void SetOrientation(LayoutOrientation orientation) {
    e.work.orientation = orientation;
    ApplyPresetTo(e.work, LayoutPreset::Stack);
    e.guides.clear();
    ApplyLive();
}

void SwapScreens() {
    std::swap(e.work.top, e.work.bottom);
    ApplyLive();
}

void BeginSession(int slot) {
    e.slot = std::clamp(slot, 0, kNumCustomLayouts - 1);
    e.last_slot = e.slot;
    e.work = GetCustomLayout(e.slot);
    e.backup = e.work;
    e.selected = -1;
    e.drag = {};
    e.guides.clear();
    e.reset_armed = false;
    ActivateCustomLayout(e.slot);
    e.dirty = true;
}

bool IsUntouchedDefault(const CustomLayout& layout) {
    CustomLayout fresh = layout;
    ApplyPresetTo(fresh, LayoutPreset::Stack);
    const auto same = [](const LayoutRect& a, const LayoutRect& b) {
        return std::abs(a.x - b.x) < 1e-4f && std::abs(a.y - b.y) < 1e-4f &&
               std::abs(a.w - b.w) < 1e-4f && std::abs(a.h - b.h) < 1e-4f;
    };
    return same(fresh.top, layout.top) && same(fresh.bottom, layout.bottom) &&
           layout.orientation == LayoutOrientation::Landscape && layout.top_opacity == 100 &&
           layout.bottom_opacity == 100 && !layout.top_on_top;
}

void CommitSlot() {
    const bool first_time = IsUntouchedDefault(e.backup);
    SetCustomLayout(e.slot, e.work);
    SaveCustomLayouts();
    if (first_time && !IsUntouchedDefault(e.work)) {
        const int bit = GetBuiltinScreenLayoutCount() + e.slot;
        SetLayoutCycleMask(GetLayoutCycleMask() | (1u << bit));
    }
}

void Finish(bool save, bool reopen_menu) {
    if (save) {
        CommitSlot();
        VideoCore::PostOverlayToast(fmt::format("Saved {}", e.work.name));
    } else {
        SetCustomLayout(e.slot, e.backup);
        SetScreenLayoutIndex(e.previous_layout_index);
        VideoCore::PostOverlayToast("Layout changes discarded");
    }
    e.active = false;
    e.touching = false;
    e.drag = {};
    RequestLayoutUpdate();
    if (reopen_menu) {
        RepaintQuickMenu();
    }
}

void SnapMove(PxRect& r, int screen) {
    e.guides.clear();
    if (!e.snapping) {
        return;
    }
    const CanvasSize c = Canvas();
    std::vector<float> xs = {0.0f, c.width / 2.0f, c.width};
    std::vector<float> ys = {0.0f, c.height / 2.0f, c.height};
    const PxRect o = ToPx(ScreenRect(1 - screen));
    xs.insert(xs.end(), {o.l, (o.l + o.r) / 2.0f, o.r});
    ys.insert(ys.end(), {o.t, (o.t + o.b) / 2.0f, o.b});

    const auto best = [](const std::array<float, 3>& edges, const std::vector<float>& lines,
                         float& delta, float& line) {
        float best_distance = kSnapDistance + 1.0f;
        for (const float edge : edges) {
            for (const float candidate : lines) {
                const float distance = std::abs(candidate - edge);
                if (distance < best_distance) {
                    best_distance = distance;
                    delta = candidate - edge;
                    line = candidate;
                }
            }
        }
        return best_distance <= kSnapDistance;
    };

    float dx = 0.0f;
    float dy = 0.0f;
    float line = 0.0f;
    if (best({r.l, (r.l + r.r) / 2.0f, r.r}, xs, dx, line)) {
        e.guides.push_back({true, line});
    } else {
        dx = 0.0f;
    }
    if (best({r.t, (r.t + r.b) / 2.0f, r.b}, ys, dy, line)) {
        e.guides.push_back({false, line});
    } else {
        dy = 0.0f;
    }
    r.l += dx;
    r.r += dx;
    r.t += dy;
    r.b += dy;
}

float SnapValue(float value, const std::vector<float>& lines, bool vertical) {
    if (!e.snapping) {
        return value;
    }
    float best_distance = kSnapDistance + 1.0f;
    float snapped = value;
    for (const float candidate : lines) {
        const float distance = std::abs(candidate - value);
        if (distance < best_distance) {
            best_distance = distance;
            snapped = candidate;
        }
    }
    if (best_distance <= kSnapDistance) {
        e.guides.push_back({vertical, snapped});
        return snapped;
    }
    return value;
}

void ClampInside(PxRect& r) {
    const CanvasSize c = Canvas();
    float shift = std::max(0.0f, -r.l);
    shift = std::min(shift, c.width - r.r);
    r.l += shift;
    r.r += shift;
    shift = std::max(0.0f, -r.t);
    shift = std::min(shift, c.height - r.b);
    r.t += shift;
    r.b += shift;
}

void MoveTo(const Point& p) {
    PxRect r = e.drag.start;
    const float dx = p.x - e.drag.grab.x;
    const float dy = p.y - e.drag.grab.y;
    r.l += dx;
    r.r += dx;
    r.t += dy;
    r.b += dy;
    ClampInside(r);
    SnapMove(r, e.drag.screen);
    ClampInside(r);
    ScreenRect(e.drag.screen) = FromPx(r);
}

void ResizeTo(const Point& pointer) {
    const CanvasSize c = Canvas();
    const int hx = e.drag.hx;
    const int hy = e.drag.hy;
    const PxRect r0 = e.drag.start;
    const float ar = AspectOf(e.drag.screen);

    e.guides.clear();
    Point p = pointer;
    const PxRect o = ToPx(ScreenRect(1 - e.drag.screen));
    if (hx != 0) {
        p.x = SnapValue(p.x, {0.0f, c.width / 2.0f, c.width, o.l, (o.l + o.r) / 2.0f, o.r}, true);
    }
    if (hy != 0) {
        p.y = SnapValue(p.y, {0.0f, c.height / 2.0f, c.height, o.t, (o.t + o.b) / 2.0f, o.b},
                        false);
    }
    p.x = std::clamp(p.x, 0.0f, c.width);
    p.y = std::clamp(p.y, 0.0f, c.height);

    const Point anchor = HandlePoint(r0, -hx, -hy);
    PxRect r = r0;
    if (!e.lock_aspect) {
        if (hx < 0) {
            r.l = std::min(p.x, r0.r - kMinWidth);
        } else if (hx > 0) {
            r.r = std::max(p.x, r0.l + kMinWidth);
        }
        const float min_height = kMinWidth / ar;
        if (hy < 0) {
            r.t = std::min(p.y, r0.b - min_height);
        } else if (hy > 0) {
            r.b = std::max(p.y, r0.t + min_height);
        }
    } else {
        const float cx = (r0.l + r0.r) / 2.0f;
        const float cy = (r0.t + r0.b) / 2.0f;
        float w;
        float max_w;
        if (hx != 0 && hy != 0) {
            w = std::max(std::abs(p.x - anchor.x), std::abs(p.y - anchor.y) * ar);
            max_w = std::min(hx < 0 ? anchor.x : c.width - anchor.x,
                             (hy < 0 ? anchor.y : c.height - anchor.y) * ar);
        } else if (hx != 0) {
            w = std::abs(p.x - anchor.x);
            max_w = std::min(hx < 0 ? anchor.x : c.width - anchor.x,
                             2.0f * std::min(cy, c.height - cy) * ar);
        } else {
            w = std::abs(p.y - anchor.y) * ar;
            max_w = std::min((hy < 0 ? anchor.y : c.height - anchor.y) * ar,
                             2.0f * std::min(cx, c.width - cx));
        }
        w = std::clamp(w, kMinWidth, std::max(kMinWidth, max_w));
        const float h = w / ar;
        if (hx != 0) {
            r.l = hx < 0 ? anchor.x - w : anchor.x;
            r.r = r.l + w;
        } else {
            r.l = cx - w / 2.0f;
            r.r = cx + w / 2.0f;
        }
        if (hy != 0) {
            r.t = hy < 0 ? anchor.y - h : anchor.y;
            r.b = r.t + h;
        } else {
            r.t = cy - h / 2.0f;
            r.b = cy + h / 2.0f;
        }
    }
    ScreenRect(e.drag.screen) = FromPx(r);
}

bool HitHandle(const Point& p, int screen, int& hx, int& hy) {
    const PxRect r = ToPx(ScreenRect(screen));
    float best = kHandleGrab * kHandleGrab;
    bool found = false;
    for (int iy = -1; iy <= 1; ++iy) {
        for (int ix = -1; ix <= 1; ++ix) {
            if (ix == 0 && iy == 0) {
                continue;
            }
            const Point h = HandlePoint(r, ix, iy);
            const float d = (h.x - p.x) * (h.x - p.x) + (h.y - p.y) * (h.y - p.y);
            if (d <= best) {
                best = d;
                hx = ix;
                hy = iy;
                found = true;
            }
        }
    }
    return found;
}

void ToggleAspect() {
    e.lock_aspect = !e.lock_aspect;
    e.dirty = true;
}

void ToggleSnapping() {
    e.snapping = !e.snapping;
    e.guides.clear();
    e.dirty = true;
}

void OpenMenu() {
    e.mode = Mode::Menu;
    e.drag = {};
    e.guides.clear();
    e.reset_armed = false;
    e.dirty = true;
}

void RunToolbar(ToolbarButton button) {
    switch (button) {
    case ToolbarButton::Aspect:
        ToggleAspect();
        break;
    case ToolbarButton::Snap:
        ToggleSnapping();
        break;
    case ToolbarButton::Swap:
        SwapScreens();
        break;
    case ToolbarButton::Menu:
        OpenMenu();
        break;
    case ToolbarButton::Done:
        Finish(true, true);
        break;
    case ToolbarButton::Count:
        break;
    }
}

void TouchBegin(const Point& p) {
    e.drag = {};
    e.guides.clear();

    for (int i = 0; i < kNumToolbarButtons; ++i) {
        if (InToolbarButton(p, i)) {
            e.drag.kind = DragKind::Button;
            e.drag.button = static_cast<ToolbarButton>(i);
            RunToolbar(e.drag.button);
            return;
        }
    }

    if (e.selected >= 0) {
        int hx = 0;
        int hy = 0;
        if (HitHandle(p, e.selected, hx, hy)) {
            e.drag.kind = DragKind::Resize;
            e.drag.screen = e.selected;
            e.drag.hx = hx;
            e.drag.hy = hy;
            e.drag.start = ToPx(ScreenRect(e.selected));
            return;
        }
    }

    const auto order = DrawOrder();
    for (int i = 1; i >= 0; --i) {
        const int screen = order[static_cast<std::size_t>(i)];
        const PxRect r = ToPx(ScreenRect(screen));
        if (p.x >= r.l && p.x <= r.r && p.y >= r.t && p.y <= r.b) {
            e.selected = screen;
            e.drag.kind = DragKind::Move;
            e.drag.screen = screen;
            e.drag.grab = p;
            e.drag.start = r;
            e.dirty = true;
            return;
        }
    }
    e.selected = -1;
    e.dirty = true;
}

void TouchMove(const Point& p) {
    switch (e.drag.kind) {
    case DragKind::Move:
        MoveTo(p);
        ApplyLive();
        break;
    case DragKind::Resize:
        ResizeTo(p);
        ApplyLive();
        break;
    default:
        break;
    }
}

void TouchEnd() {
    if (!e.guides.empty()) {
        e.guides.clear();
        e.dirty = true;
    }
    e.drag = {};
}

void Nudge(float dx, float dy) {
    if (e.selected < 0) {
        return;
    }
    PxRect r = ToPx(ScreenRect(e.selected));
    r.l += dx;
    r.r += dx;
    r.t += dy;
    r.b += dy;
    ClampInside(r);
    ScreenRect(e.selected) = FromPx(r);
    ApplyLive();
}

void ScaleSelected(float factor) {
    if (e.selected < 0) {
        return;
    }
    const CanvasSize c = Canvas();
    const PxRect r = ToPx(ScreenRect(e.selected));
    const float cx = (r.l + r.r) / 2.0f;
    const float cy = (r.t + r.b) / 2.0f;
    const float ar = AspectOf(e.selected);
    float w = std::max(kMinWidth, r.Width() * factor);
    w = std::min({w, c.width, c.height * ar});
    const float h = w / ar;
    PxRect n{cx - w / 2.0f, cy - h / 2.0f, cx + w / 2.0f, cy + h / 2.0f};
    ClampInside(n);
    ScreenRect(e.selected) = FromPx(n);
    ApplyLive();
}

void HandleDirectionKeys(const LayoutEditorInput& in, Clock::time_point now) {
    constexpr std::array<std::uint32_t, 4> bits = {Btn::Up, Btn::Down, Btn::Left, Btn::Right};
    constexpr std::array<std::pair<float, float>, 4> panel = {
        std::pair{0.0f, -1.0f}, std::pair{0.0f, 1.0f}, std::pair{-1.0f, 0.0f},
        std::pair{1.0f, 0.0f}};
    for (std::size_t i = 0; i < bits.size(); ++i) {
        if ((in.held & bits[i]) == 0) {
            continue;
        }
        const bool fresh = (in.pressed & bits[i]) != 0;
        if (fresh) {
            e.repeat_started[i] = now;
            e.repeat_last[i] = now;
        } else if (now - e.repeat_started[i] < kRepeatDelay ||
                   now - e.repeat_last[i] < kRepeatInterval) {
            continue;
        } else {
            e.repeat_last[i] = now;
        }
        const float step =
            now - e.repeat_started[i] > std::chrono::milliseconds(1400) ? 3.0f : 1.0f;
        const Point d = PanelDirectionToCanvas(panel[i].first, panel[i].second);
        Nudge(d.x * step, d.y * step);
    }
}

void HandleScaleKeys(const LayoutEditorInput& in, Clock::time_point now) {
    static Clock::time_point last{};
    const bool shrink = (in.held & Btn::ZL) != 0;
    const bool grow = (in.held & Btn::ZR) != 0;
    if (shrink == grow) {
        return;
    }
    const bool fresh = (in.pressed & (Btn::ZL | Btn::ZR)) != 0;
    if (!fresh && now - last < kRepeatInterval * 2) {
        return;
    }
    last = now;
    ScaleSelected(grow ? 1.0f + kScaleStep : 1.0f - kScaleStep);
}

std::string ScreenLabel(int screen) {
    const int opacity = screen == 0 ? e.work.top_opacity : e.work.bottom_opacity;
    const char* name = screen == 0 ? "Top" : "Bottom";
    return opacity < 100 ? fmt::format("{} {}%", name, opacity) : std::string{name};
}

std::string Readout() {
    if (e.selected < 0) {
        return fmt::format("{}: {} tap a screen to edit it", e.work.name,
                           LayoutOrientationName(e.work.orientation));
    }
    const PxRect r = ToPx(ScreenRect(e.selected));
    const float native = e.selected == 0 ? 400.0f : 320.0f;
    return fmt::format("{}  X {}  Y {}  W {}  H {}  {}%", e.selected == 0 ? "Top" : "Bottom",
                       static_cast<int>(std::lround(r.l)), static_cast<int>(std::lround(r.t)),
                       static_cast<int>(std::lround(r.Width())),
                       static_cast<int>(std::lround(r.Height())),
                       static_cast<int>(std::lround(r.Width() / native * 100.0f)));
}

struct MenuRowView {
    std::string label;
    std::string value;
    bool action;
};

MenuRowView DescribeRow(MenuRow row) {
    switch (row) {
    case MenuRow::Slot:
        return {"Layout slot", e.work.name, false};
    case MenuRow::Name:
        return {"Rename", e.work.name, true};
    case MenuRow::Orientation:
        return {"Orientation", LayoutOrientationName(e.work.orientation), false};
    case MenuRow::Preset:
        return {"Start from preset",
                LayoutPresetName(static_cast<LayoutPreset>(e.preset_choice)), false};
    case MenuRow::Swap:
        return {"Swap screens", "", true};
    case MenuRow::TopOpacity:
        return {"Top screen opacity", fmt::format("{}%", e.work.top_opacity), false};
    case MenuRow::BottomOpacity:
        return {"Bottom screen opacity", fmt::format("{}%", e.work.bottom_opacity), false};
    case MenuRow::DrawnOnTop:
        return {"Drawn in front", e.work.top_on_top ? "Top screen" : "Bottom screen", false};
    case MenuRow::CopyFrom:
        return {"Copy layout from", CustomLayoutName(e.copy_source), false};
    case MenuRow::Reset:
        return {e.reset_armed ? "Press A again to reset" : "Reset this layout", "", true};
    case MenuRow::Aspect:
        return {"Keep aspect ratio", e.lock_aspect ? "On" : "Off", false};
    case MenuRow::Snap:
        return {"Snapping", e.snapping ? "On" : "Off", false};
    case MenuRow::Save:
        return {"Save and exit", "", true};
    case MenuRow::Discard:
        return {"Discard and exit", "", true};
    case MenuRow::Count:
        break;
    }
    return {};
}

std::string PromptName() {
    HorizonKeyboardRequest request;
    request.layout = HorizonKeyboardRequest::Layout::Normal;
    request.max_length = 24;
    request.min_length = 1;
    request.header = "Layout name";
    request.guide = "Name this layout";
    std::string text;
    if (ShowHorizonKeyboard(request, &text) == HorizonKeyboardResult::Confirmed) {
        return text;
    }
    return {};
}

void StepRow(MenuRow row, int dir, bool confirm) {
    const int wrap_slots = kNumCustomLayouts;
    switch (row) {
    case MenuRow::Slot:
        if (!confirm) {
            CommitSlot();
            BeginSession((e.slot + dir + wrap_slots) % wrap_slots);
        }
        break;
    case MenuRow::Name:
        if (confirm) {
            const std::string name = PromptName();
            if (!name.empty()) {
                e.work.name = name;
                ApplyLive();
            }
        }
        break;
    case MenuRow::Orientation: {
        const int next = (static_cast<int>(e.work.orientation) + (confirm ? 1 : dir) + 3) % 3;
        SetOrientation(static_cast<LayoutOrientation>(next));
        break;
    }
    case MenuRow::Preset:
        if (confirm) {
            ApplyPresetTo(e.work, static_cast<LayoutPreset>(e.preset_choice));
            ApplyLive();
        } else {
            e.preset_choice = (e.preset_choice + dir + kNumLayoutPresets) % kNumLayoutPresets;
        }
        break;
    case MenuRow::Swap:
        if (confirm) {
            SwapScreens();
        }
        break;
    case MenuRow::TopOpacity:
        if (!confirm) {
            e.work.top_opacity =
                std::clamp(e.work.top_opacity + dir * kOpacityStep, kMinOpacity, 100);
            ApplyLive();
        }
        break;
    case MenuRow::BottomOpacity:
        if (!confirm) {
            e.work.bottom_opacity =
                std::clamp(e.work.bottom_opacity + dir * kOpacityStep, kMinOpacity, 100);
            ApplyLive();
        }
        break;
    case MenuRow::DrawnOnTop:
        e.work.top_on_top = !e.work.top_on_top;
        ApplyLive();
        break;
    case MenuRow::CopyFrom:
        if (confirm) {
            if (e.copy_source != e.slot) {
                const std::string name = e.work.name;
                e.work = GetCustomLayout(e.copy_source);
                e.work.name = name;
                ApplyLive();
            }
        } else {
            e.copy_source = (e.copy_source + dir + wrap_slots) % wrap_slots;
        }
        break;
    case MenuRow::Reset:
        if (confirm) {
            if (e.reset_armed) {
                e.work = {};
                e.work.name = fmt::format("Custom {}", e.slot + 1);
                ApplyPresetTo(e.work, LayoutPreset::Stack);
                e.reset_armed = false;
                ApplyLive();
            } else {
                e.reset_armed = true;
            }
        }
        break;
    case MenuRow::Aspect:
        ToggleAspect();
        break;
    case MenuRow::Snap:
        ToggleSnapping();
        break;
    case MenuRow::Save:
        if (confirm) {
            Finish(true, true);
        }
        break;
    case MenuRow::Discard:
        if (confirm) {
            Finish(false, true);
        }
        break;
    case MenuRow::Count:
        break;
    }
    if (row != MenuRow::Reset) {
        e.reset_armed = false;
    }
    e.dirty = true;
}

void UpdateMenu(const LayoutEditorInput& in) {
    int up = 0;
    int left = 0;
    const auto move = [&](std::uint32_t bit, float dx, float dy) {
        if ((in.pressed & bit) == 0) {
            return;
        }
        const Point d = PanelDirectionToCanvas(dx, dy);
        if (std::abs(d.y) > 0.5f) {
            up += d.y < 0 ? -1 : 1;
        } else {
            left += d.x < 0 ? -1 : 1;
        }
    };
    move(Btn::Up, 0.0f, -1.0f);
    move(Btn::Down, 0.0f, 1.0f);
    move(Btn::Left, -1.0f, 0.0f);
    move(Btn::Right, 1.0f, 0.0f);

    if (up != 0) {
        e.menu_row = (e.menu_row + up + kNumMenuRows) % kNumMenuRows;
        e.reset_armed = false;
        e.dirty = true;
    }
    const auto row = static_cast<MenuRow>(e.menu_row);
    if (left != 0) {
        StepRow(row, left, false);
    }
    if ((in.pressed & Btn::A) != 0) {
        StepRow(row, 1, true);
    }
    if ((in.pressed & (Btn::B | Btn::Plus)) != 0 && e.active) {
        e.mode = Mode::Edit;
        e.reset_armed = false;
        e.dirty = true;
    }
}

void UpdateEdit(const LayoutEditorInput& in) {
    const auto now = Clock::now();

    if (in.touching) {
        const Point p = PanelToCanvas(in.touch_x, in.touch_y);
        if (!e.touching) {
            TouchBegin(p);
        } else {
            TouchMove(p);
        }
    } else if (e.touching) {
        TouchEnd();
    }
    e.touching = in.touching;
    if (!e.active || e.mode != Mode::Edit) {
        return;
    }

    if ((in.pressed & Btn::X) != 0) {
        ToggleAspect();
    }
    if ((in.pressed & Btn::Y) != 0) {
        ToggleSnapping();
    }
    if ((in.pressed & (Btn::L | Btn::R)) != 0) {
        const int delta = (in.pressed & Btn::R) != 0 ? 1 : -1;
        e.selected = e.selected < 0 ? (delta > 0 ? 0 : 1) : (e.selected + delta + 2) % 2;
        e.dirty = true;
    }
    if ((in.pressed & (Btn::A | Btn::B)) != 0) {
        OpenMenu();
        return;
    }
    if ((in.pressed & Btn::Plus) != 0) {
        Finish(true, true);
        return;
    }
    HandleDirectionKeys(in, now);
    HandleScaleKeys(in, now);
}

void Publish() {
    VideoCore::OverlayMenuState state;
    state.visible = true;
    state.rotation_override = static_cast<int>(Rotation());

    VideoCore::OverlayEditorView& view = state.editor;
    view.active = true;
    view.rotation = Rotation();

    const CanvasSize c = Canvas();
    for (const int screen : DrawOrder()) {
        const LayoutRect& r = ScreenRect(screen);
        VideoCore::OverlayEditorBox box;
        box.x = r.x;
        box.y = r.y;
        box.w = r.w;
        box.h = r.h;
        box.selected = e.selected == screen;
        box.top_screen = screen == 0;
        box.label = ScreenLabel(screen);
        view.boxes.push_back(std::move(box));
    }
    for (const Guide& guide : e.guides) {
        view.guides.push_back({guide.vertical, guide.position / (guide.vertical ? c.width : c.height)});
    }

    if (e.mode == Mode::Edit) {
        static constexpr std::array<const char*, kNumToolbarButtons> labels = {
            "Aspect", "Snap", "Swap", "Menu", "Done"};
        for (int i = 0; i < kNumToolbarButtons; ++i) {
            const ToolbarRect r = ToolbarButtonRect(i);
            VideoCore::OverlayEditorButton button;
            button.x = r.x / c.width;
            button.y = r.y / c.height;
            button.w = r.w / c.width;
            button.h = r.h / c.height;
            button.label = labels[static_cast<std::size_t>(i)];
            button.active = (i == static_cast<int>(ToolbarButton::Aspect) && e.lock_aspect) ||
                            (i == static_cast<int>(ToolbarButton::Snap) && e.snapping);
            view.buttons.push_back(std::move(button));
        }
        view.readout = Readout();
        view.hint = "Drag to move   X Aspect   Y Snap   A Menu   + Done";
    } else {
        state.title = "Layout Editor";
        state.hint = "A Select   Left/Right Change   B Back";
        for (int i = 0; i < kNumMenuRows; ++i) {
            const MenuRowView row = DescribeRow(static_cast<MenuRow>(i));
            state.items.push_back({row.label, row.value, row.action, false});
        }
        state.selected = e.menu_row;
    }
    VideoCore::SetOverlayMenuState(state);
}

} // namespace

bool IsLayoutEditorActive() {
    return e.active;
}

void OpenLayoutEditor() {
    e = Editor{.last_slot = e.last_slot};
    e.active = true;
    e.previous_layout_index = GetScreenLayoutIndex();
    const int active = GetActiveCustomLayout();
    BeginSession(active >= 0 ? active : e.last_slot);
    e.copy_source = (e.slot + 1) % kNumCustomLayouts;
    e.mode = Mode::Edit;
    ApplyLive();
    Publish();
    e.dirty = false;
}

void UpdateLayoutEditor(const LayoutEditorInput& input) {
    if (!e.active) {
        return;
    }
    if (e.mode == Mode::Edit) {
        UpdateEdit(input);
    } else {
        UpdateMenu(input);
    }
    if (e.active && e.dirty) {
        e.dirty = false;
        Publish();
    }
}

void CloseLayoutEditor(bool save) {
    if (e.active) {
        Finish(save, false);
    }
}

} // namespace SwitchFrontend
