// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string_view>
#include <vector>

#include "common/settings.h"
#include "core/frontend/framebuffer_layout.h"
#include "video_core/overlay.h"
#include "video_core/overlay_geometry.h"
#include "video_core/renderer_vulkan/overlay_font.h"

namespace VideoCore {

namespace OverlayFont = Vulkan::OverlayFont;

namespace {
struct OverlayCanvas {
    float width;
    float height;
    u32 rotation;

    float ShortEdge() const {
        return std::min(width, height);
    }
};

OverlayCanvas MakeOverlayCanvas(const Layout::FramebufferLayout& layout,
                                u32 rotation = GetOverlayRotation()) {
    const bool upright = rotation == 90 || rotation == 270;
    return {static_cast<float>(upright ? layout.height : layout.width),
            static_cast<float>(upright ? layout.width : layout.height), rotation};
}

class OverlayBuilder {
public:
    OverlayBuilder(std::vector<float>& verts, const OverlayCanvas& canvas)
        : verts{verts}, canvas{canvas} {
        const bool upright = canvas.rotation == 90 || canvas.rotation == 270;
        inv_w = 2.0f / (upright ? canvas.height : canvas.width);
        inv_h = 2.0f / (upright ? canvas.width : canvas.height);
    }

    u32 VertexCount() const {
        return static_cast<u32>(verts.size() / kFloatsPerVertex);
    }

    void AddRect(float x0, float y0, float x1, float y1) {
        PushQuad(x0, y0, x1, y1, OverlayFont::kWhiteU, OverlayFont::kWhiteV, OverlayFont::kWhiteU,
                 OverlayFont::kWhiteV);
    }

    // Width in output pixels that a string occupies.
    static float Measure(std::string_view text, float scale) {
        float width = 0.0f;
        for (char c : text) {
            width += OverlayFont::GlyphFor(c).xadvance * scale;
        }
        return width;
    }

    void AddText(float ox, float oy, std::string_view text, float scale) {
        float pen = ox;
        for (char c : text) {
            const OverlayFont::Glyph& g = OverlayFont::GlyphFor(c);
            if (g.w > 0.0f && g.h > 0.0f) {
                const float qx = pen + g.xoff * scale;
                const float qy = oy + g.yoff * scale;
                PushQuad(qx, qy, qx + g.w * scale, qy + g.h * scale, g.u0, g.v0, g.u1, g.v1);
            }
            pen += g.xadvance * scale;
        }
    }

private:
    static constexpr int kFloatsPerVertex = 4;

    void PushQuad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1) {
        const std::array<float, 2> tl = Project(x0, y0);
        const std::array<float, 2> tr = Project(x1, y0);
        const std::array<float, 2> br = Project(x1, y1);
        const std::array<float, 2> bl = Project(x0, y1);
        const auto push = [this](const std::array<float, 2>& p, float u, float v) {
            verts.insert(verts.end(), {p[0], p[1], u, v});
        };
        push(tl, u0, v0);
        push(tr, u1, v0);
        push(br, u1, v1);
        push(tl, u0, v0);
        push(br, u1, v1);
        push(bl, u0, v1);
    }

    std::array<float, 2> Project(float x, float y) const {
        float px = x;
        float py = y;
        switch (canvas.rotation) {
        case 90:
            px = canvas.height - y;
            py = x;
            break;
        case 180:
            px = canvas.width - x;
            py = canvas.height - y;
            break;
        case 270:
            px = y;
            py = canvas.width - x;
            break;
        default:
            break;
        }
        return {px * inv_w - 1.0f, py * inv_h - 1.0f};
    }

    std::vector<float>& verts;
    OverlayCanvas canvas;
    float inv_w;
    float inv_h;
};

OverlayGeometry LabelOverlay(std::vector<float>&& verts, u32 box_vertices, u32 glyph_vertices,
                             const std::array<float, 4>& box_color,
                             const std::array<float, 4>& text_color) {
    OverlayGeometry geometry;
    geometry.vertices = std::move(verts);
    geometry.batches.push_back({box_color, 0, box_vertices});
    if (glyph_vertices > 0) {
        geometry.batches.push_back({text_color, box_vertices, glyph_vertices});
    }
    return geometry;
}
} // namespace

static OverlayGeometry BuildFpsOverlayForEye(const Layout::FramebufferLayout& layout, float game_fps) {
    char text[16];
    const int fps = std::clamp(static_cast<int>(std::lround(game_fps)), 0, 999);
    std::snprintf(text, sizeof(text), "FPS %d", fps);

    const OverlayCanvas canvas = MakeOverlayCanvas(layout);
    const float w = canvas.width;
    const float h = canvas.height;
    if (w <= 0.0f || h <= 0.0f) {
        return {};
    }

    const float em = std::max(14.0f, std::round(canvas.ShortEdge() / 32.0f));
    const float scale = em / OverlayFont::kBakePixelHeight;
    const float margin = std::round(em * 0.6f);
    const float pad = std::round(em * 0.35f);

    float ink_top = OverlayFont::kAscent;
    float ink_bottom = 0.0f;
    for (const char* p = text; *p != '\0'; ++p) {
        const OverlayFont::Glyph& g = OverlayFont::GlyphFor(*p);
        if (g.h > 0.0f) {
            ink_top = std::min(ink_top, g.yoff);
            ink_bottom = std::max(ink_bottom, g.yoff + g.h);
        }
    }

    std::vector<float> verts;
    verts.reserve(256);
    OverlayBuilder builder{verts, canvas};

    const float text_w = OverlayBuilder::Measure(text, scale);

    builder.AddRect(margin - pad, margin + ink_top * scale - pad, margin + text_w + pad,
                    margin + ink_bottom * scale + pad);
    const u32 box_vertices = builder.VertexCount();

    builder.AddText(margin, margin, text, scale);
    const u32 glyph_vertices = builder.VertexCount() - box_vertices;

    constexpr std::array<float, 4> box_color = {0.0f, 0.0f, 0.0f, 0.55f};
    constexpr std::array<float, 4> text_color = {0.53f, 1.0f, 0.53f, 1.0f};

    return LabelOverlay(std::move(verts), box_vertices, glyph_vertices, box_color, text_color);
}

static OverlayGeometry BuildShaderNoticeOverlayForEye(const Layout::FramebufferLayout& layout, u32 pending) {
    char text[32];
    if (pending > 0) {
        std::snprintf(text, sizeof(text), "Compiling shaders  %u", pending);
    } else {
        std::snprintf(text, sizeof(text), "Compiling shaders");
    }

    const OverlayCanvas canvas = MakeOverlayCanvas(layout);
    const float w = canvas.width;
    const float h = canvas.height;
    if (w <= 0.0f || h <= 0.0f) {
        return {};
    }

    const float em = std::max(14.0f, std::round(canvas.ShortEdge() / 32.0f));
    const float scale = em / OverlayFont::kBakePixelHeight;
    const float margin = std::round(em * 0.6f);
    const float pad = std::round(em * 0.35f);

    float ink_top = OverlayFont::kAscent;
    float ink_bottom = 0.0f;
    for (const char* p = text; *p != '\0'; ++p) {
        const OverlayFont::Glyph& g = OverlayFont::GlyphFor(*p);
        if (g.h > 0.0f) {
            ink_top = std::min(ink_top, g.yoff);
            ink_bottom = std::max(ink_bottom, g.yoff + g.h);
        }
    }

    std::vector<float> verts;
    verts.reserve(256);
    OverlayBuilder builder{verts, canvas};

    const float text_w = OverlayBuilder::Measure(text, scale);

    const float ox = margin;
    const float oy = h - margin - pad - ink_bottom * scale;

    builder.AddRect(ox - pad, oy + ink_top * scale - pad, ox + text_w + pad,
                    oy + ink_bottom * scale + pad);
    const u32 box_vertices = builder.VertexCount();

    builder.AddText(ox, oy, text, scale);
    const u32 glyph_vertices = builder.VertexCount() - box_vertices;

    constexpr std::array<float, 4> box_color = {0.0f, 0.0f, 0.0f, 0.55f};
    constexpr std::array<float, 4> text_color = {1.0f, 0.82f, 0.35f, 1.0f};

    return LabelOverlay(std::move(verts), box_vertices, glyph_vertices, box_color, text_color);
}

static OverlayGeometry BuildToastOverlayForEye(const Layout::FramebufferLayout& layout, std::string_view text) {
    if (text.empty()) {
        return {};
    }

    const OverlayCanvas canvas = MakeOverlayCanvas(layout);
    const float w = canvas.width;
    const float h = canvas.height;
    if (w <= 0.0f || h <= 0.0f) {
        return {};
    }

    const float em = std::max(16.0f, std::round(canvas.ShortEdge() / 28.0f));
    const float scale = em / OverlayFont::kBakePixelHeight;
    const float margin = std::round(em * 1.2f);
    const float pad = std::round(em * 0.45f);

    float ink_top = OverlayFont::kAscent;
    float ink_bottom = 0.0f;
    for (const char c : text) {
        const OverlayFont::Glyph& g = OverlayFont::GlyphFor(c);
        if (g.h > 0.0f) {
            ink_top = std::min(ink_top, g.yoff);
            ink_bottom = std::max(ink_bottom, g.yoff + g.h);
        }
    }

    std::vector<float> verts;
    verts.reserve(512);
    OverlayBuilder builder{verts, canvas};

    const float text_w = OverlayBuilder::Measure(text, scale);

    const float ox = std::round((w - text_w) / 2.0f);
    const float oy = h - margin - pad - ink_bottom * scale;

    builder.AddRect(ox - pad, oy + ink_top * scale - pad, ox + text_w + pad,
                    oy + ink_bottom * scale + pad);
    const u32 box_vertices = builder.VertexCount();

    builder.AddText(ox, oy, text, scale);
    const u32 glyph_vertices = builder.VertexCount() - box_vertices;

    constexpr std::array<float, 4> box_color = {0.05f, 0.06f, 0.08f, 0.85f};
    constexpr std::array<float, 4> text_color = {1.0f, 1.0f, 1.0f, 1.0f};

    return LabelOverlay(std::move(verts), box_vertices, glyph_vertices, box_color, text_color);
}

static OverlayGeometry BuildQuickMenuOverlayForEye(const Layout::FramebufferLayout& layout,
                                      const OverlayMenuState& state) {
    if (!state.visible || (state.items.empty() && state.title.empty())) {
        return {};
    }

    const OverlayCanvas canvas = MakeOverlayCanvas(
        layout, state.rotation_override >= 0 ? static_cast<u32>(state.rotation_override)
                                              : GetOverlayRotation());
    const float w = canvas.width;
    const float h = canvas.height;
    if (w <= 0.0f || h <= 0.0f) {
        return {};
    }

    std::vector<float> verts;
    verts.reserve(2048);
    OverlayBuilder builder{verts, canvas};

    const float em = std::max(18.0f, std::round(canvas.ShortEdge() / 26.0f));
    const float title_em = std::round(em * 1.18f);
    const float scale = em / OverlayFont::kBakePixelHeight;
    const float title_scale = title_em / OverlayFont::kBakePixelHeight;
    const float line_h = OverlayFont::kLineHeight * scale;
    const float title_line_h = OverlayFont::kLineHeight * title_scale;
    const float row_h = std::round(line_h * 1.5f);
    const float footer_h = line_h;
    const float pad = std::round(em * 0.9f);
    const float sep_gap = std::round(row_h * 0.4f);
    const float col_gap = em * 1.4f;

    float max_row_w = 0.0f;
    for (const auto& item : state.items) {
        float rw = OverlayBuilder::Measure(item.label, scale);
        if (!item.value.empty()) {
            rw += col_gap + OverlayBuilder::Measure(item.value, scale);
        }
        max_row_w = std::max(max_row_w, rw);
    }
    const int n = static_cast<int>(state.items.size());
    const float inner_w = std::max({max_row_w, OverlayBuilder::Measure(state.title, title_scale),
                                    OverlayBuilder::Measure(state.hint, scale)});
    const float panel_w = std::clamp(inner_w + 2.0f * pad, 0.35f * w, 0.92f * w);
    const float chrome_h = pad + title_line_h + sep_gap + sep_gap + footer_h + pad;
    const int max_rows = std::max(1, static_cast<int>((0.94f * h - chrome_h) / row_h));
    const int visible = std::min(n, max_rows);
    const int first = n > visible
                          ? std::clamp(state.selected - visible / 2, 0, n - visible)
                          : 0;
    const int last = first + visible;
    const float panel_h = chrome_h + static_cast<float>(visible) * row_h;
    const float panel_x0 = std::round((w - panel_w) / 2.0f);
    const float panel_y0 = std::round((h - panel_h) / 2.0f);
    const float panel_x1 = panel_x0 + panel_w;
    const float panel_y1 = panel_y0 + panel_h;

    std::vector<OverlayBatch> batches;
    const auto emit = [&](const std::array<float, 4>& color, u32 start) {
        const u32 count = builder.VertexCount() - start;
        if (count > 0) {
            batches.push_back({color, start, count});
        }
    };

    constexpr std::array<float, 4> c_dim = {0.0f, 0.0f, 0.0f, 0.55f};
    constexpr std::array<float, 4> c_panel = {0.10f, 0.11f, 0.14f, 0.96f};
    constexpr std::array<float, 4> c_accent = {0.30f, 0.34f, 0.45f, 0.9f};
    constexpr std::array<float, 4> c_highlight = {0.20f, 0.45f, 0.85f, 0.9f};
    constexpr std::array<float, 4> c_title = {1.0f, 1.0f, 1.0f, 1.0f};
    constexpr std::array<float, 4> c_row = {0.82f, 0.85f, 0.92f, 1.0f};
    constexpr std::array<float, 4> c_header = {0.55f, 0.62f, 0.80f, 1.0f};
    constexpr std::array<float, 4> c_sel = {1.0f, 1.0f, 1.0f, 1.0f};
    constexpr std::array<float, 4> c_footer = {0.60f, 0.63f, 0.72f, 1.0f};

    // Dim the running game.
    {
        const u32 s = builder.VertexCount();
        builder.AddRect(0.0f, 0.0f, w, h);
        emit(c_dim, s);
    }
    {
        const u32 s = builder.VertexCount();
        builder.AddRect(panel_x0, panel_y0, panel_x1, panel_y1);
        emit(c_panel, s);
    }

    float pen_y = panel_y0 + pad;
    const float title_x =
        std::round(panel_x0 + (panel_w - OverlayBuilder::Measure(state.title, title_scale)) / 2.0f);
    const float title_y = pen_y;
    pen_y += title_line_h + sep_gap * 0.5f;
    const float underline_y = std::round(pen_y);
    pen_y += sep_gap * 0.5f;
    const float rows_top = pen_y;
    pen_y = rows_top + static_cast<float>(visible) * row_h + sep_gap * 0.5f;
    const float footer_line_y = std::round(pen_y);
    pen_y += sep_gap * 0.5f;
    const float footer_y = pen_y;

    {
        const u32 s = builder.VertexCount();
        const float lx0 = panel_x0 + pad;
        const float lx1 = panel_x1 - pad;
        const float th = std::max(1.0f, std::round(em / 12.0f));
        builder.AddRect(lx0, underline_y, lx1, underline_y + th);
        builder.AddRect(lx0, footer_line_y, lx1, footer_line_y + th);
        emit(c_accent, s);
    }

    const bool has_selection = n > 0 && state.selected >= 0 && state.selected < n &&
                               !state.items[state.selected].is_header;

    if (n > visible) {
        const u32 s = builder.VertexCount();
        const float bar_w = std::max(2.0f, std::round(em / 6.0f));
        const float bar_x1 = panel_x1 - std::round(pad * 0.2f);
        const float track = static_cast<float>(visible) * row_h;
        const float thumb_h = std::max(row_h * 0.5f, track * static_cast<float>(visible) / n);
        const float thumb_y =
            rows_top + (track - thumb_h) * static_cast<float>(first) / (n - visible);
        builder.AddRect(bar_x1 - bar_w, thumb_y, bar_x1, thumb_y + thumb_h);
        emit(c_accent, s);
    }

    if (has_selection) {
        const u32 s = builder.VertexCount();
        const float top = rows_top + static_cast<float>(state.selected - first) * row_h;
        const float inset = std::round(row_h * 0.08f);
        builder.AddRect(panel_x0 + pad * 0.5f, top + inset, panel_x1 - pad * 0.5f,
                        top + row_h - inset);
        emit(c_highlight, s);
    }

    // Title.
    {
        const u32 s = builder.VertexCount();
        builder.AddText(title_x, title_y, state.title, title_scale);
        emit(c_title, s);
    }

    const auto add_row = [&](int i) {
        const auto& item = state.items[i];
        const float top = rows_top + static_cast<float>(i - first) * row_h;
        const float ty = std::round(top + (row_h - line_h) / 2.0f);
        builder.AddText(panel_x0 + pad, ty, item.label, scale);
        if (!item.value.empty()) {
            const float vx = panel_x1 - pad - OverlayBuilder::Measure(item.value, scale);
            builder.AddText(vx, ty, item.value, scale);
        }
    };

    {
        const u32 s = builder.VertexCount();
        for (int i = first; i < last; ++i) {
            if (i != state.selected && !state.items[i].is_header) {
                add_row(i);
            }
        }
        emit(c_row, s);
    }

    {
        const u32 s = builder.VertexCount();
        for (int i = first; i < last; ++i) {
            if (!state.items[i].is_header) {
                continue;
            }
            add_row(i);
            const float top = rows_top + static_cast<float>(i - first) * row_h;
            const float rule_x0 = panel_x0 + pad +
                                  OverlayBuilder::Measure(state.items[i].label, scale) + em * 0.6f;
            const float rule_x1 = panel_x1 - pad;
            const float rule_y = std::round(top + row_h / 2.0f);
            if (rule_x1 > rule_x0) {
                builder.AddRect(rule_x0, rule_y, rule_x1,
                                rule_y + std::max(1.0f, std::round(em / 16.0f)));
            }
        }
        emit(c_header, s);
    }
    if (has_selection) {
        const u32 s = builder.VertexCount();
        add_row(state.selected);
        emit(c_sel, s);
    }

    if (!state.hint.empty()) {
        const u32 s = builder.VertexCount();
        const float fx =
            std::round(panel_x0 + (panel_w - OverlayBuilder::Measure(state.hint, scale)) / 2.0f);
        builder.AddText(fx, footer_y, state.hint, scale);
        emit(c_footer, s);
    }

    OverlayGeometry geometry;
    geometry.vertices = std::move(verts);
    geometry.batches = std::move(batches);
    return geometry;
}

static OverlayGeometry BuildLayoutEditorOverlayForEye(const Layout::FramebufferLayout& layout,
                                                      const OverlayEditorView& view) {
    const OverlayCanvas canvas = MakeOverlayCanvas(layout, view.rotation);
    const float w = canvas.width;
    const float h = canvas.height;
    if (w <= 0.0f || h <= 0.0f) {
        return {};
    }

    std::vector<float> verts;
    verts.reserve(4096);
    OverlayBuilder builder{verts, canvas};
    std::vector<OverlayBatch> batches;
    const auto emit = [&](const std::array<float, 4>& color, u32 first) {
        const u32 count = builder.VertexCount() - first;
        if (count > 0) {
            batches.push_back({color, first, count});
        }
    };

    const float short_edge = canvas.ShortEdge();
    const float em = std::max(14.0f, std::round(short_edge / 34.0f));
    const float scale = em / OverlayFont::kBakePixelHeight;
    const float line_h = OverlayFont::kLineHeight * scale;
    const float thin = std::max(2.0f, std::round(short_edge / 240.0f));
    const float handle = OverlayEditorHandleHalf * short_edge;

    const auto frame = [&](float x0, float y0, float x1, float y1, float t) {
        builder.AddRect(x0, y0, x1, y0 + t);
        builder.AddRect(x0, y1 - t, x1, y1);
        builder.AddRect(x0, y0 + t, x0 + t, y1 - t);
        builder.AddRect(x1 - t, y0 + t, x1, y1 - t);
    };

    const OverlayEditorBox* selected = nullptr;
    {
        const u32 s = builder.VertexCount();
        for (const OverlayEditorBox& box : view.boxes) {
            if (box.selected) {
                selected = &box;
                builder.AddRect(box.x * w, box.y * h, (box.x + box.w) * w, (box.y + box.h) * h);
            }
        }
        emit({1.0f, 1.0f, 1.0f, 0.10f}, s);
    }
    for (const bool top : {true, false}) {
        const u32 s = builder.VertexCount();
        for (const OverlayEditorBox& box : view.boxes) {
            if (box.top_screen != top) {
                continue;
            }
            const float t = box.selected ? thin * 2.0f : thin;
            frame(box.x * w, box.y * h, (box.x + box.w) * w, (box.y + box.h) * h, t);
        }
        emit(top ? std::array<float, 4>{0.35f, 0.85f, 1.0f, 0.95f}
                 : std::array<float, 4>{1.0f, 0.65f, 0.25f, 0.95f},
             s);
    }

    {
        const u32 s = builder.VertexCount();
        for (const OverlayEditorGuide& guide : view.guides) {
            if (guide.vertical) {
                builder.AddRect(guide.position * w - thin / 2.0f, 0.0f,
                                guide.position * w + thin / 2.0f, h);
            } else {
                builder.AddRect(0.0f, guide.position * h - thin / 2.0f, w,
                                guide.position * h + thin / 2.0f);
            }
        }
        emit({1.0f, 0.25f, 0.85f, 0.9f}, s);
    }

    if (selected != nullptr) {
        const float x0 = selected->x * w;
        const float y0 = selected->y * h;
        const float x1 = (selected->x + selected->w) * w;
        const float y1 = (selected->y + selected->h) * h;
        const std::array<float, 3> xs = {x0, (x0 + x1) / 2.0f, x1};
        const std::array<float, 3> ys = {y0, (y0 + y1) / 2.0f, y1};
        const auto handles = [&](float inset) {
            for (int iy = 0; iy < 3; ++iy) {
                for (int ix = 0; ix < 3; ++ix) {
                    if (ix == 1 && iy == 1) {
                        continue;
                    }
                    builder.AddRect(xs[ix] - handle + inset, ys[iy] - handle + inset,
                                    xs[ix] + handle - inset, ys[iy] + handle - inset);
                }
            }
        };
        u32 s = builder.VertexCount();
        handles(0.0f);
        emit({0.0f, 0.0f, 0.0f, 0.85f}, s);
        s = builder.VertexCount();
        handles(thin);
        emit({1.0f, 1.0f, 1.0f, 1.0f}, s);
    }

    const float pad = std::round(em * 0.45f);
    const auto label_box = [&](float x, float y, const std::string& text) {
        builder.AddRect(x, y, x + OverlayBuilder::Measure(text, scale) + 2.0f * pad,
                        y + line_h + pad);
    };
    const auto label_text = [&](float x, float y, const std::string& text) {
        builder.AddText(x + pad, y + pad * 0.5f, text, scale);
    };

    {
        const u32 s = builder.VertexCount();
        for (const OverlayEditorButton& button : view.buttons) {
            if (!button.active) {
                builder.AddRect(button.x * w, button.y * h, (button.x + button.w) * w,
                                (button.y + button.h) * h);
            }
        }
        emit({0.0f, 0.0f, 0.0f, 0.68f}, s);
    }
    {
        const u32 s = builder.VertexCount();
        for (const OverlayEditorButton& button : view.buttons) {
            if (button.active) {
                builder.AddRect(button.x * w, button.y * h, (button.x + button.w) * w,
                                (button.y + button.h) * h);
            }
        }
        emit({0.18f, 0.5f, 0.95f, 0.9f}, s);
    }

    const float readout_y = h - line_h - pad * 3.0f;
    const float hint_y = readout_y - line_h - pad * 1.5f;
    {
        const u32 s = builder.VertexCount();
        for (const OverlayEditorBox& box : view.boxes) {
            label_box(box.x * w, box.y * h, box.label);
        }
        if (!view.readout.empty()) {
            label_box(pad, readout_y, view.readout);
        }
        if (!view.hint.empty()) {
            label_box(pad, hint_y, view.hint);
        }
        emit({0.0f, 0.0f, 0.0f, 0.68f}, s);
    }
    {
        const u32 s = builder.VertexCount();
        for (const OverlayEditorBox& box : view.boxes) {
            label_text(box.x * w, box.y * h, box.label);
        }
        for (const OverlayEditorButton& button : view.buttons) {
            const float tw = OverlayBuilder::Measure(button.label, scale);
            builder.AddText(std::round((button.x + button.w / 2.0f) * w - tw / 2.0f),
                            std::round((button.y + button.h / 2.0f) * h - line_h / 2.0f),
                            button.label, scale);
        }
        if (!view.readout.empty()) {
            label_text(pad, readout_y, view.readout);
        }
        if (!view.hint.empty()) {
            label_text(pad, hint_y, view.hint);
        }
        emit({1.0f, 1.0f, 1.0f, 1.0f}, s);
    }

    OverlayGeometry geometry;
    geometry.vertices = std::move(verts);
    geometry.batches = std::move(batches);
    return geometry;
}

namespace {

struct EyeRegion {
    float x;
    float y;
    float width;
    float height;
};

std::optional<EyeRegion> CardboardContentRegion(const Layout::FramebufferLayout& layout) {
    bool have = false;
    u32 left = 0, top = 0, right = 0, bottom = 0;
    const auto include = [&](const Common::Rectangle<u32>& r, bool enabled) {
        if (!enabled) {
            return;
        }
        left = have ? std::min(left, r.left) : r.left;
        top = have ? std::min(top, r.top) : r.top;
        right = have ? std::max(right, r.right) : r.right;
        bottom = have ? std::max(bottom, r.bottom) : r.bottom;
        have = true;
    };
    include(layout.top_screen, layout.top_screen_enabled);
    include(layout.bottom_screen, layout.bottom_screen_enabled);
    include(layout.additional_screen, layout.additional_screen_enabled);
    if (!have || right <= left || bottom <= top) {
        return std::nullopt;
    }
    return EyeRegion{static_cast<float>(left), static_cast<float>(top),
                     static_cast<float>(right - left), static_cast<float>(bottom - top)};
}

template <typename Build>
OverlayGeometry BuildForBothEyes(const Layout::FramebufferLayout& layout, Build&& build,
                                 u32 rotation = GetOverlayRotation()) {
    if (rotation != 0) {
        return build(layout);
    }

    Layout::FramebufferLayout eye_layout = layout;
    std::array<EyeRegion, 2> regions;
    const float panel_w = static_cast<float>(layout.width);
    const float panel_h = static_cast<float>(layout.height);
    switch (layout.render_3d_mode) {
    case Settings::StereoRenderOption::SideBySide:
        regions = {EyeRegion{0.0f, 0.0f, panel_w * 0.5f, panel_h},
                   EyeRegion{panel_w * 0.5f, 0.0f, panel_w * 0.5f, panel_h}};
        break;
    case Settings::StereoRenderOption::SideBySideFull:
        eye_layout.width = layout.width / 2;
        regions = {EyeRegion{0.0f, 0.0f, panel_w * 0.5f, panel_h},
                   EyeRegion{panel_w * 0.5f, 0.0f, panel_w * 0.5f, panel_h}};
        break;
    case Settings::StereoRenderOption::CardboardVR: {
        eye_layout.width = layout.width / 2;
        regions = {EyeRegion{0.0f, 0.0f, panel_w * 0.5f, panel_h},
                   EyeRegion{panel_w * 0.5f, 0.0f, panel_w * 0.5f, panel_h}};
        if (const auto content = CardboardContentRegion(layout)) {
            const float right_dx = static_cast<float>(layout.cardboard.top_screen_right_eye) -
                                   static_cast<float>(layout.top_screen.left) + panel_w * 0.5f;
            regions = {*content, {content->x + right_dx, content->y, content->width,
                                  content->height}};
            eye_layout.width = static_cast<u32>(content->width);
            eye_layout.height = static_cast<u32>(content->height);
        }
        break;
    }
    default:
        return build(layout);
    }

    OverlayGeometry eye = build(eye_layout);
    if (eye.Empty()) {
        return eye;
    }

    const std::size_t floats = eye.vertices.size();
    const u32 vertices = static_cast<u32>(floats / OverlayFloatsPerVertex);
    OverlayGeometry both;
    both.vertices.resize(floats * 2);
    for (std::size_t i = 0; i < floats; i += OverlayFloatsPerVertex) {
        for (int half = 0; half < 2; ++half) {
            const EyeRegion& r = regions[half];
            float* out = &both.vertices[half * floats + i];
            std::copy_n(&eye.vertices[i], OverlayFloatsPerVertex, out);
            out[0] = ((eye.vertices[i] + 1.0f) * 0.5f * r.width + r.x) / panel_w * 2.0f - 1.0f;
            out[1] = ((eye.vertices[i + 1] + 1.0f) * 0.5f * r.height + r.y) / panel_h * 2.0f - 1.0f;
        }
    }
    for (int half = 0; half < 2; ++half) {
        for (const OverlayBatch& batch : eye.batches) {
            both.batches.push_back({batch.color, batch.first + half * vertices, batch.count});
        }
    }
    return both;
}

} // namespace

OverlayGeometry BuildFpsOverlay(const Layout::FramebufferLayout& layout, float game_fps) {
    return BuildForBothEyes(layout, [game_fps](const Layout::FramebufferLayout& eye) {
        return BuildFpsOverlayForEye(eye, game_fps);
    });
}

OverlayGeometry BuildShaderNoticeOverlay(const Layout::FramebufferLayout& layout, u32 pending) {
    return BuildForBothEyes(layout, [pending](const Layout::FramebufferLayout& eye) {
        return BuildShaderNoticeOverlayForEye(eye, pending);
    });
}

OverlayGeometry BuildToastOverlay(const Layout::FramebufferLayout& layout, std::string_view text) {
    return BuildForBothEyes(layout, [text](const Layout::FramebufferLayout& eye) {
        return BuildToastOverlayForEye(eye, text);
    });
}

OverlayGeometry BuildQuickMenuOverlay(const Layout::FramebufferLayout& layout,
                                      const OverlayMenuState& state) {
    OverlayGeometry geometry = BuildForBothEyes(
        layout,
        [&state](const Layout::FramebufferLayout& eye) {
            return BuildQuickMenuOverlayForEye(eye, state);
        },
        state.rotation_override >= 0 ? static_cast<u32>(state.rotation_override)
                                     : GetOverlayRotation());
    if (!state.editor.active) {
        return geometry;
    }

    OverlayGeometry editor = BuildForBothEyes(
        layout,
        [&state](const Layout::FramebufferLayout& eye) {
            return BuildLayoutEditorOverlayForEye(eye, state.editor);
        },
        state.editor.rotation);
    const u32 base = static_cast<u32>(geometry.vertices.size() / OverlayFloatsPerVertex);
    geometry.vertices.insert(geometry.vertices.end(), editor.vertices.begin(),
                             editor.vertices.end());
    for (const OverlayBatch& batch : editor.batches) {
        geometry.batches.push_back({batch.color, batch.first + base, batch.count});
    }
    return geometry;
}

} // namespace VideoCore
