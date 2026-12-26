#include "candidate_window.h"
#include "ui_theme.h"
#include "../common/guids.h"

#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace hkstroke {
namespace {

template <typename T>
void SafeRelease(T*& ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

constexpr wchar_t kFontFamily[] = L"Microsoft JhengHei UI";
constexpr wchar_t kLocaleName[] = L"zh-HK";

struct ItemBox {
    D2D1_RECT_F rect{};
    D2D1_RECT_F key_rect{};
    D2D1_RECT_F text_rect{};
    std::wstring key_label;
    std::wstring text;
    bool selected = false;
};

struct PanelLayout {
    float width = 0.0f;
    float height = 0.0f;
    float corner_radius = 12.0f;
    float pad_x = 12.0f;
    float pad_y = 10.0f;
    float header_height = 28.0f;
    bool  show_header = false;
    bool  is_prediction = false;
    bool  is_vertical = false;
    bool  show_nav = false;
    std::wstring stroke_glyphs;
    std::wstring page_text;
    D2D1_RECT_F header_rect{};
    D2D1_RECT_F badge_rect{};
    D2D1_RECT_F page_rect{};
    D2D1_RECT_F prev_rect{};
    D2D1_RECT_F next_rect{};
    std::vector<ItemBox> items;
};

struct SharedDWriteResources {
    ID2D1Factory*   d2d_factory = nullptr;
    IDWriteFactory* dw_factory  = nullptr;

    IDWriteTextFormat* fmt_candidate = nullptr;
    IDWriteTextFormat* fmt_key       = nullptr;
    IDWriteTextFormat* fmt_stroke    = nullptr;
    IDWriteTextFormat* fmt_meta      = nullptr;
    IDWriteTextFormat* fmt_badge     = nullptr;
    IDWriteTextFormat* fmt_nav       = nullptr;
    float cached_font_pt = 0.0f;

    ~SharedDWriteResources() { ReleaseAll(); }

    void ReleaseFormats() {
        SafeRelease(fmt_candidate);
        SafeRelease(fmt_key);
        SafeRelease(fmt_stroke);
        SafeRelease(fmt_meta);
        SafeRelease(fmt_badge);
        SafeRelease(fmt_nav);
        cached_font_pt = 0.0f;
    }

    void ReleaseAll() {
        ReleaseFormats();
        SafeRelease(dw_factory);
        SafeRelease(d2d_factory);
    }

    bool EnsureFactories() {
        if (!d2d_factory) {
            HRESULT hr = D2D1CreateFactory(
                D2D1_FACTORY_TYPE_SINGLE_THREADED,
                &d2d_factory);
            if (FAILED(hr)) return false;
        }
        if (!dw_factory) {
            HRESULT hr = DWriteCreateFactory(
                DWRITE_FACTORY_TYPE_SHARED,
                __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(&dw_factory));
            if (FAILED(hr)) return false;
        }
        return true;
    }

    bool EnsureFormats(float font_pt) {
        if (!EnsureFactories()) return false;
        font_pt = std::clamp(font_pt, 10.0f, 36.0f);
        if (fmt_candidate && std::fabs(cached_font_pt - font_pt) < 0.01f) {
            return true;
        }
        ReleaseFormats();

        // DirectWrite uses DIPs (1/96 in); pt -> DIP = pt * 96/72.
        float cand_dip   = font_pt * (96.0f / 72.0f);
        float key_dip    = std::max(10.5f, cand_dip * 0.54f);
        float stroke_dip = std::max(13.0f, cand_dip * 0.72f);
        float meta_dip   = std::max(10.5f, cand_dip * 0.54f);
        float badge_dip  = std::max(10.0f, cand_dip * 0.52f);
        float nav_dip    = std::max(13.0f, cand_dip * 0.76f);

        auto make_fmt = [&](IDWriteTextFormat** out, float size, DWRITE_FONT_WEIGHT weight,
                            DWRITE_TEXT_ALIGNMENT halign, DWRITE_PARAGRAPH_ALIGNMENT valign) -> bool {
            HRESULT hr = dw_factory->CreateTextFormat(
                kFontFamily, nullptr, weight,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                size, kLocaleName, out);
            if (FAILED(hr) || !*out) return false;
            (*out)->SetTextAlignment(halign);
            (*out)->SetParagraphAlignment(valign);
            (*out)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            return true;
        };

        bool ok =
            make_fmt(&fmt_candidate, cand_dip, DWRITE_FONT_WEIGHT_NORMAL,
                     DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER) &&
            make_fmt(&fmt_key, key_dip, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                     DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER) &&
            make_fmt(&fmt_stroke, stroke_dip, DWRITE_FONT_WEIGHT_MEDIUM,
                     DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER) &&
            make_fmt(&fmt_meta, meta_dip, DWRITE_FONT_WEIGHT_NORMAL,
                     DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER) &&
            make_fmt(&fmt_badge, badge_dip, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                     DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER) &&
            make_fmt(&fmt_nav, nav_dip, DWRITE_FONT_WEIGHT_NORMAL,
                     DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

        if (!ok) {
            ReleaseFormats();
            return false;
        }
        cached_font_pt = font_pt;
        return true;
    }

    float MeasureTextWidth(const std::wstring& text, IDWriteTextFormat* fmt, float max_w = 2000.0f) {
        if (text.empty() || !dw_factory || !fmt) return 0.0f;
        IDWriteTextLayout* layout = nullptr;
        HRESULT hr = dw_factory->CreateTextLayout(
            text.c_str(), static_cast<UINT32>(text.size()),
            fmt, max_w, 200.0f, &layout);
        if (FAILED(hr) || !layout) return 0.0f;
        DWRITE_TEXT_METRICS m{};
        layout->GetMetrics(&m);
        layout->Release();
        return std::ceil(m.widthIncludingTrailingWhitespace);
    }

    float MeasureTextHeight(const std::wstring& text, IDWriteTextFormat* fmt) {
        if (!dw_factory || !fmt) return 24.0f;
        const wchar_t* sample = text.empty() ? L"港" : text.c_str();
        UINT32 len = text.empty() ? 1u : static_cast<UINT32>(text.size());
        IDWriteTextLayout* layout = nullptr;
        HRESULT hr = dw_factory->CreateTextLayout(sample, len, fmt, 400.0f, 200.0f, &layout);
        if (FAILED(hr) || !layout) return 24.0f;
        DWRITE_TEXT_METRICS m{};
        layout->GetMetrics(&m);
        layout->Release();
        return std::ceil(m.height);
    }
};

PanelLayout ComputePanelLayout(SharedDWriteResources& res,
                               const CandidateViewState& state,
                               const AppSettings& settings) {
    PanelLayout lay{};
    const float cand_dip = std::clamp(settings.font_size_pt, 10.0f, 36.0f) * (96.0f / 72.0f);
    lay.is_vertical = (settings.layout == UiLayout::Vertical);
    lay.is_prediction = (state.mode == CandidateMode::Prediction);
    lay.corner_radius = 12.0f;
    lay.pad_x = std::round(std::clamp(cand_dip * 0.48f, 10.0f, 16.0f));
    lay.pad_y = std::round(std::clamp(cand_dip * 0.36f, 8.0f, 13.0f));

    if (lay.is_prediction) {
        lay.show_header = true;
        lay.stroke_glyphs.clear();
    } else if (!state.raw_strokes.empty()) {
        lay.show_header = true;
        lay.stroke_glyphs = ui::BuildStrokeGlyphString(state.raw_strokes);
    }

    if (state.total_pages > 1 || state.has_more_pages) {
        lay.show_nav = true;
        size_t total = std::max<size_t>(state.total_pages, state.page_index + 1);
        lay.page_text = std::to_wstring(state.page_index + 1) + L"/" + std::to_wstring(total);
    }

    const float header_content_h = std::max(
        res.MeasureTextHeight(L"一", res.fmt_stroke),
        res.MeasureTextHeight(L"聯想", res.fmt_badge) + 8.0f);
    lay.header_height = lay.show_header ? std::max(24.0f, header_content_h + 6.0f) : 0.0f;

    const float text_h = res.MeasureTextHeight(L"香港", res.fmt_candidate);
    const float item_h = std::max(cand_dip + 12.0f, text_h + 10.0f);
    const float key_h = std::max(17.0f, std::round(cand_dip * 0.88f));
    const float item_pad_x = std::round(std::clamp(cand_dip * 0.36f, 7.0f, 12.0f));
    const float key_gap = 6.0f;
    const float item_gap = lay.is_vertical ? 3.0f : 5.0f;
    const float header_gap = lay.show_header ? 7.0f : 0.0f;

    // Resolve selection labels cleanly (customizable!)
    const auto& sel_src = state.selection_keys.empty() ? settings.keys.selection_keys : state.selection_keys;
    const size_t count = state.candidates.size();
    lay.items.reserve(count);

    float max_label_w = key_h;
    std::vector<float> label_widths(count, key_h);
    std::vector<float> text_widths(count, 0.0f);
    std::vector<std::wstring> labels(count);

    for (size_t i = 0; i < count; ++i) {
        if (i < sel_src.size()) {
            labels[i] = ui::FormatVkShortLabel(sel_src[i]);
        } else {
            labels[i] = std::to_wstring(i + 1);
        }
        float lw = std::max(key_h, res.MeasureTextWidth(labels[i], res.fmt_key) + 8.0f);
        label_widths[i] = lw;
        max_label_w = std::max(max_label_w, lw);
        text_widths[i] = res.MeasureTextWidth(state.candidates[i].text, res.fmt_candidate);
    }

    // Measure header required width
    float header_left_w = 0.0f;
    float badge_w = 0.0f;
    float badge_h = std::max(18.0f, res.MeasureTextHeight(L"聯想", res.fmt_badge) + 6.0f);
    if (lay.is_prediction) {
        badge_w = res.MeasureTextWidth(L"聯想", res.fmt_badge) + 14.0f;
        header_left_w = badge_w;
    } else if (!lay.stroke_glyphs.empty()) {
        header_left_w = res.MeasureTextWidth(lay.stroke_glyphs, res.fmt_stroke) + 4.0f;
    }

    const float nav_btn_w = 20.0f;
    const float nav_gap = 2.0f;
    const float page_w = lay.show_nav ? (res.MeasureTextWidth(lay.page_text, res.fmt_meta) + 4.0f) : 0.0f;
    const float header_right_w = lay.show_nav ? (page_w + 6.0f + nav_btn_w * 2.0f + nav_gap) : 0.0f;
    const float min_header_w = header_left_w + (header_right_w > 0.0f ? (18.0f + header_right_w) : 0.0f);

    const float items_top = lay.pad_y + lay.header_height + header_gap;

    if (!lay.is_vertical) {
        float row_w = 0.0f;
        for (size_t i = 0; i < count; ++i) {
            float iw = item_pad_x + label_widths[i] + key_gap + text_widths[i] + item_pad_x;
            row_w += iw;
            if (i + 1 < count) row_w += item_gap;
        }
        // If no header shown, append nav buttons inline on right.
        float inline_nav_w = (!lay.show_header && lay.show_nav) ? (10.0f + header_right_w) : 0.0f;
        float content_w = std::max({ row_w + inline_nav_w, min_header_w, 120.0f });
        lay.width = std::ceil(content_w + lay.pad_x * 2.0f);
        lay.height = std::ceil(items_top + item_h + lay.pad_y);

        float x = lay.pad_x;
        for (size_t i = 0; i < count; ++i) {
            float iw = item_pad_x + label_widths[i] + key_gap + text_widths[i] + item_pad_x;
            ItemBox box{};
            box.rect = D2D1::RectF(x, items_top, x + iw, items_top + item_h);
            float ky = items_top + (item_h - key_h) * 0.5f;
            box.key_rect = D2D1::RectF(x + item_pad_x, ky, x + item_pad_x + label_widths[i], ky + key_h);
            box.text_rect = D2D1::RectF(box.key_rect.right + key_gap, items_top, box.rect.right - item_pad_x + 2.0f, items_top + item_h);
            box.key_label = std::move(labels[i]);
            box.text = state.candidates[i].text;
            box.selected = (static_cast<int>(i) == state.highlighted_index);
            lay.items.push_back(std::move(box));
            x += iw + item_gap;
        }
    } else {
        float max_row_w = 0.0f;
        for (size_t i = 0; i < count; ++i) {
            float iw = item_pad_x + max_label_w + key_gap + text_widths[i] + item_pad_x + 12.0f;
            max_row_w = std::max(max_row_w, iw);
        }
        float content_w = std::max({ max_row_w, min_header_w, 176.0f });
        lay.width = std::ceil(content_w + lay.pad_x * 2.0f);

        float y = items_top;
        for (size_t i = 0; i < count; ++i) {
            ItemBox box{};
            box.rect = D2D1::RectF(lay.pad_x, y, lay.width - lay.pad_x, y + item_h);
            float ky = y + (item_h - key_h) * 0.5f;
            box.key_rect = D2D1::RectF(lay.pad_x + item_pad_x, ky, lay.pad_x + item_pad_x + max_label_w, ky + key_h);
            box.text_rect = D2D1::RectF(box.key_rect.right + key_gap + 2.0f, y, box.rect.right - item_pad_x, y + item_h);
            box.key_label = std::move(labels[i]);
            box.text = state.candidates[i].text;
            box.selected = (static_cast<int>(i) == state.highlighted_index);
            lay.items.push_back(std::move(box));
            y += item_h + (i + 1 < count ? item_gap : 0.0f);
        }
        lay.height = std::ceil(y + lay.pad_y);
    }

    if (lay.show_header) {
        lay.header_rect = D2D1::RectF(lay.pad_x, lay.pad_y, lay.width - lay.pad_x, lay.pad_y + lay.header_height);
        if (lay.is_prediction) {
            float by = lay.header_rect.top + (lay.header_height - badge_h) * 0.5f - 1.0f;
            lay.badge_rect = D2D1::RectF(lay.header_rect.left, by, lay.header_rect.left + badge_w, by + badge_h);
        }
        if (lay.show_nav) {
            float cy = lay.header_rect.top + lay.header_height * 0.5f - 1.0f;
            float btn_h = 20.0f;
            lay.next_rect = D2D1::RectF(lay.header_rect.right - nav_btn_w, cy - btn_h * 0.5f,
                                        lay.header_rect.right, cy + btn_h * 0.5f);
            lay.prev_rect = D2D1::RectF(lay.next_rect.left - nav_gap - nav_btn_w, cy - btn_h * 0.5f,
                                        lay.next_rect.left - nav_gap, cy + btn_h * 0.5f);
            lay.page_rect = D2D1::RectF(lay.prev_rect.left - 6.0f - page_w, lay.header_rect.top,
                                        lay.prev_rect.left - 6.0f, lay.header_rect.bottom - 2.0f);
        }
    } else if (lay.show_nav) {
        float cy = items_top + item_h * 0.5f;
        float btn_h = 20.0f;
        lay.next_rect = D2D1::RectF(lay.width - lay.pad_x - nav_btn_w, cy - btn_h * 0.5f,
                                    lay.width - lay.pad_x, cy + btn_h * 0.5f);
        lay.prev_rect = D2D1::RectF(lay.next_rect.left - nav_gap - nav_btn_w, cy - btn_h * 0.5f,
                                    lay.next_rect.left - nav_gap, cy + btn_h * 0.5f);
        lay.page_rect = D2D1::RectF(lay.prev_rect.left - 6.0f - page_w, items_top,
                                    lay.prev_rect.left - 6.0f, items_top + item_h);
    }

    return lay;
}

bool PointInRectF(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

void DrawCandidatePanel(ID2D1RenderTarget* rt,
                        SharedDWriteResources& res,
                        const PanelLayout& lay,
                        const CandidateViewState& state,
                        const ui::Palette& pal,
                        float ox, float oy,
                        int hover_index,
                        int hover_nav) {
    ID2D1SolidColorBrush* brush = nullptr;
    if (FAILED(rt->CreateSolidColorBrush(pal.panel_bg, &brush)) || !brush) return;

    const D2D1_RECT_F panel_rect = D2D1::RectF(ox + 0.5f, oy + 0.5f, ox + lay.width - 0.5f, oy + lay.height - 0.5f);
    const D2D1_ROUNDED_RECT panel_rr = D2D1::RoundedRect(panel_rect, lay.corner_radius, lay.corner_radius);

    // Panel glass fill
    brush->SetColor(pal.panel_bg);
    rt->FillRoundedRectangle(panel_rr, brush);

    // Delicate inner top sheen line (inset past corner curve)
    brush->SetColor(pal.panel_top_sheen);
    rt->DrawLine(
        D2D1::Point2F(panel_rect.left + lay.corner_radius + 4.0f, panel_rect.top + 1.0f),
        D2D1::Point2F(panel_rect.right - lay.corner_radius - 4.0f, panel_rect.top + 1.0f),
        brush, 0.75f);

    // Subtle outer hairline border
    brush->SetColor(pal.panel_border);
    rt->DrawRoundedRectangle(panel_rr, brush, 1.0f);

    // Header: stroke glyphs OR 聯想 badge + pagination
    if (lay.show_header) {
        if (lay.is_prediction) {
            D2D1_RECT_F br = D2D1::RectF(ox + lay.badge_rect.left, oy + lay.badge_rect.top,
                                         ox + lay.badge_rect.right, oy + lay.badge_rect.bottom);
            D2D1_ROUNDED_RECT badge_rr = D2D1::RoundedRect(br, 6.0f, 6.0f);
            brush->SetColor(pal.badge_bg);
            rt->FillRoundedRectangle(badge_rr, brush);
            brush->SetColor(pal.badge_border);
            rt->DrawRoundedRectangle(badge_rr, brush, 1.0f);
            brush->SetColor(pal.badge_text);
            rt->DrawTextW(L"聯想", 2, res.fmt_badge, br, brush);
        } else if (!lay.stroke_glyphs.empty()) {
            D2D1_RECT_F sr = D2D1::RectF(ox + lay.header_rect.left + 2.0f, oy + lay.header_rect.top,
                                         ox + (lay.show_nav ? lay.page_rect.left - 8.0f : lay.header_rect.right),
                                         oy + lay.header_rect.bottom - 2.0f);
            brush->SetColor(pal.header_stroke_text);
            rt->DrawTextW(lay.stroke_glyphs.c_str(), static_cast<UINT32>(lay.stroke_glyphs.size()),
                          res.fmt_stroke, sr, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }

        // Hairline divider below header
        float div_y = oy + lay.header_rect.bottom + 2.5f;
        brush->SetColor(pal.header_divider);
        rt->DrawLine(D2D1::Point2F(ox + lay.pad_x, div_y),
                     D2D1::Point2F(ox + lay.width - lay.pad_x, div_y),
                     brush, 1.0f);
    }

    // Pagination indicator & arrows
    if (lay.show_nav) {
        D2D1_RECT_F pr = D2D1::RectF(ox + lay.page_rect.left, oy + lay.page_rect.top,
                                     ox + lay.page_rect.right, oy + lay.page_rect.bottom);
        brush->SetColor(pal.header_muted_text);
        rt->DrawTextW(lay.page_text.c_str(), static_cast<UINT32>(lay.page_text.size()),
                      res.fmt_meta, pr, brush);

        bool can_prev = (state.page_index > 0);
        bool can_next = (state.has_more_pages || state.page_index + 1 < state.total_pages);

        auto draw_nav_btn = [&](const D2D1_RECT_F& r, const wchar_t* glyph, bool enabled, bool hovered) {
            D2D1_RECT_F dr = D2D1::RectF(ox + r.left, oy + r.top, ox + r.right, oy + r.bottom);
            if (enabled && hovered) {
                brush->SetColor(pal.nav_hover_bg);
                rt->FillRoundedRectangle(D2D1::RoundedRect(dr, 5.0f, 5.0f), brush);
            }
            brush->SetColor(enabled ? pal.nav_text : pal.nav_disabled_text);
            rt->DrawTextW(glyph, 1, res.fmt_nav, dr, brush);
        };
        draw_nav_btn(lay.prev_rect, L"\u2039", can_prev, hover_nav == -1);
        draw_nav_btn(lay.next_rect, L"\u203A", can_next, hover_nav == 1);
    }

    // Candidate items (strictly NO 出碼 hints!)
    for (size_t i = 0; i < lay.items.size(); ++i) {
        const ItemBox& item = lay.items[i];
        D2D1_RECT_F ir = D2D1::RectF(ox + item.rect.left, oy + item.rect.top,
                                     ox + item.rect.right, oy + item.rect.bottom);
        D2D1_ROUNDED_RECT item_rr = D2D1::RoundedRect(ir, 8.0f, 8.0f);

        if (item.selected) {
            brush->SetColor(pal.item_selected_bg);
            rt->FillRoundedRectangle(item_rr, brush);
            brush->SetColor(pal.item_selected_border);
            rt->DrawRoundedRectangle(item_rr, brush, 1.0f);

            if (lay.is_vertical) {
                // Win11 Fluent left accent pill bar
                float bar_h = (ir.bottom - ir.top) * 0.50f;
                float bar_y = (ir.top + ir.bottom - bar_h) * 0.5f;
                D2D1_ROUNDED_RECT bar = D2D1::RoundedRect(
                    D2D1::RectF(ir.left + 2.0f, bar_y, ir.left + 5.0f, bar_y + bar_h),
                    1.5f, 1.5f);
                brush->SetColor(pal.accent);
                rt->FillRoundedRectangle(bar, brush);
            }
        } else if (static_cast<int>(i) == hover_index) {
            brush->SetColor(pal.item_hover_bg);
            rt->FillRoundedRectangle(item_rr, brush);
        }

        // Selection key chip
        D2D1_RECT_F kr = D2D1::RectF(ox + item.key_rect.left, oy + item.key_rect.top,
                                     ox + item.key_rect.right, oy + item.key_rect.bottom);
        D2D1_ROUNDED_RECT key_rr = D2D1::RoundedRect(kr, 5.0f, 5.0f);
        brush->SetColor(item.selected ? pal.key_label_selected_bg : pal.key_label_bg);
        rt->FillRoundedRectangle(key_rr, brush);
        brush->SetColor(item.selected ? pal.key_label_selected_text : pal.key_label_text);
        rt->DrawTextW(item.key_label.c_str(), static_cast<UINT32>(item.key_label.size()),
                      res.fmt_key, kr, brush);

        // Candidate character/phrase text
        D2D1_RECT_F tr = D2D1::RectF(ox + item.text_rect.left, oy + item.text_rect.top,
                                     ox + item.text_rect.right, oy + item.text_rect.bottom);
        brush->SetColor(item.selected ? pal.candidate_selected_text : pal.candidate_text);
        rt->DrawTextW(item.text.c_str(), static_cast<UINT32>(item.text.size()),
                      res.fmt_candidate, tr, brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    }

    brush->Release();
}

bool SaveWicBitmapToPng(IWICImagingFactory* wic, IWICBitmap* bitmap, const std::wstring& path) {
    if (!wic || !bitmap || path.empty()) return false;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    bool ok = false;

    HRESULT hr = wic->CreateStream(&stream);
    if (SUCCEEDED(hr)) hr = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(hr)) hr = wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (SUCCEEDED(hr)) hr = encoder->Initialize(stream, WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = encoder->CreateNewFrame(&frame, nullptr);
    if (SUCCEEDED(hr)) hr = frame->Initialize(nullptr);
    if (SUCCEEDED(hr)) {
        UINT w = 0, h = 0;
        bitmap->GetSize(&w, &h);
        hr = frame->SetSize(w, h);
    }
    if (SUCCEEDED(hr)) {
        WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
        hr = frame->SetPixelFormat(&pf);
    }
    if (SUCCEEDED(hr)) hr = frame->WriteSource(bitmap, nullptr);
    if (SUCCEEDED(hr)) hr = frame->Commit();
    if (SUCCEEDED(hr)) hr = encoder->Commit();
    ok = SUCCEEDED(hr);

    SafeRelease(frame);
    SafeRelease(encoder);
    SafeRelease(stream);
    return ok;
}

} // namespace

// ---------------------------------------------------------------------------
// CandidateWindow::Impl
// ---------------------------------------------------------------------------

struct CandidateWindow::Impl {
    HWND hwnd = nullptr;
    HINSTANCE hinst = nullptr;
    bool created = false;
    bool visible = false;
    bool tracking_mouse = false;
    float scale = 1.0f;

    AppSettings settings = AppSettings::MakeDefaults();
    CandidateViewState state;
    PanelLayout layout;

    SelectCallback on_select;
    PageCallback on_page;

    SharedDWriteResources res;
    ID2D1HwndRenderTarget* rt = nullptr;

    int hover_index = -1;
    int hover_nav = 0; // -1 = prev, 1 = next

    ~Impl() {
        SafeRelease(rt);
    }

    static bool EnsureWindowClass(HINSTANCE hinst) {
        static bool registered = false;
        if (registered) return true;

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = WndProc;
        wc.hInstance = hinst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = kCandidateWindowClass;
        if (RegisterClassExW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            registered = true;
            return true;
        }
        return false;
    }

    void DiscardRenderTarget() {
        SafeRelease(rt);
    }

    bool EnsureRenderTarget() {
        if (!hwnd) return false;
        if (!res.EnsureFactories()) return false;
        if (rt) return true;

        RECT rc{};
        GetClientRect(hwnd, &rc);
        D2D1_SIZE_U size = D2D1::SizeU(
            static_cast<UINT32>(std::max<LONG>(1, rc.right - rc.left)),
            static_cast<UINT32>(std::max<LONG>(1, rc.bottom - rc.top)));

        D2D1_RENDER_TARGET_PROPERTIES rtp = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            scale * 96.0f, scale * 96.0f);
        D2D1_HWND_RENDER_TARGET_PROPERTIES hrtp = D2D1::HwndRenderTargetProperties(
            hwnd, size, D2D1_PRESENT_OPTIONS_NONE);

        HRESULT hr = res.d2d_factory->CreateHwndRenderTarget(rtp, hrtp, &rt);
        return SUCCEEDED(hr) && rt != nullptr;
    }

    void UpdateBackdrop() {
        if (!hwnd) return;
        bool is_dark = ui::ResolveIsDark(settings.theme);
        ui::ApplyWin11WindowAttributes(hwnd, is_dark, settings.use_acrylic, true);
    }

    void Relayout() {
        if (!res.EnsureFormats(settings.font_size_pt)) return;
        layout = ComputePanelLayout(res, state, settings);
    }

    void Paint() {
        if (!hwnd || !visible) return;
        if (!res.EnsureFormats(settings.font_size_pt)) return;
        if (!EnsureRenderTarget()) return;

        int px_w = std::max(1, static_cast<int>(std::ceil(layout.width * scale)));
        int px_h = std::max(1, static_cast<int>(std::ceil(layout.height * scale)));
        rt->Resize(D2D1::SizeU(static_cast<UINT32>(px_w), static_cast<UINT32>(px_h)));
        rt->SetDpi(scale * 96.0f, scale * 96.0f);

        bool is_dark = ui::ResolveIsDark(settings.theme);
        ui::Palette pal = ui::MakePalette(is_dark, settings.opacity_percent, settings.use_acrylic);

        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        DrawCandidatePanel(rt, res, layout, state, pal, 0.0f, 0.0f, hover_index, hover_nav);
        HRESULT hr = rt->EndDraw();
        if (hr == D2DERR_RECREATE_TARGET) {
            DiscardRenderTarget();
        }
    }

    void HandleMouseMove(LPARAM lparam) {
        if (!tracking_mouse && hwnd) {
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            TrackMouseEvent(&tme);
            tracking_mouse = true;
        }
        float x = static_cast<float>(static_cast<short>(LOWORD(lparam))) / scale;
        float y = static_cast<float>(static_cast<short>(HIWORD(lparam))) / scale;

        int new_item = -1;
        int new_nav = 0;
        if (layout.show_nav) {
            if (PointInRectF(layout.prev_rect, x, y)) new_nav = -1;
            else if (PointInRectF(layout.next_rect, x, y)) new_nav = 1;
        }
        if (new_nav == 0) {
            for (size_t i = 0; i < layout.items.size(); ++i) {
                if (PointInRectF(layout.items[i].rect, x, y)) {
                    new_item = static_cast<int>(i);
                    break;
                }
            }
        }
        if (new_item != hover_index || new_nav != hover_nav) {
            hover_index = new_item;
            hover_nav = new_nav;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
    }

    void HandleClick(LPARAM lparam) {
        float x = static_cast<float>(static_cast<short>(LOWORD(lparam))) / scale;
        float y = static_cast<float>(static_cast<short>(HIWORD(lparam))) / scale;

        if (layout.show_nav) {
            if (PointInRectF(layout.prev_rect, x, y) && state.page_index > 0) {
                if (on_page) on_page(-1);
                return;
            }
            if (PointInRectF(layout.next_rect, x, y) &&
                (state.has_more_pages || state.page_index + 1 < state.total_pages)) {
                if (on_page) on_page(1);
                return;
            }
        }
        for (size_t i = 0; i < layout.items.size(); ++i) {
            if (PointInRectF(layout.items[i].rect, x, y)) {
                if (on_select) on_select(i);
                return;
            }
        }
    }

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
        Impl* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            CREATESTRUCTW* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
            self = reinterpret_cast<Impl*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            return DefWindowProcW(hwnd, msg, wparam, lparam);
        }
        if (!self) return DefWindowProcW(hwnd, msg, wparam, lparam);

        switch (msg) {
            case WM_MOUSEACTIVATE:
                return MA_NOACTIVATE;
            case WM_ERASEBKGND:
                return 1;
            case WM_PAINT: {
                PAINTSTRUCT ps{};
                BeginPaint(hwnd, &ps);
                self->Paint();
                EndPaint(hwnd, &ps);
                return 0;
            }
            case WM_MOUSEMOVE:
                self->HandleMouseMove(lparam);
                return 0;
            case WM_MOUSELEAVE:
                self->tracking_mouse = false;
                if (self->hover_index != -1 || self->hover_nav != 0) {
                    self->hover_index = -1;
                    self->hover_nav = 0;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            case WM_LBUTTONUP:
                self->HandleClick(lparam);
                return 0;
            case WM_MOUSEWHEEL: {
                int delta = GET_WHEEL_DELTA_WPARAM(wparam);
                if (delta != 0 && self->on_page) {
                    self->on_page(delta > 0 ? -1 : 1);
                }
                return 0;
            }
            case WM_SETTINGCHANGE:
                self->UpdateBackdrop();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            case WM_DPICHANGED: {
                UINT dpi = HIWORD(wparam);
                if (dpi >= 72) self->scale = static_cast<float>(dpi) / 96.0f;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            default:
                return DefWindowProcW(hwnd, msg, wparam, lparam);
        }
    }
};

CandidateWindow::CandidateWindow() : impl_(std::make_unique<Impl>()) {}
CandidateWindow::~CandidateWindow() { Destroy(); }

bool CandidateWindow::Create(HINSTANCE hinstance) {
    if (!impl_) return false;
    if (impl_->created && impl_->hwnd) return true;

    impl_->hinst = hinstance ? hinstance : GetModuleHandleW(nullptr);
    if (!Impl::EnsureWindowClass(impl_->hinst)) {
        return false;
    }

    impl_->hwnd = CreateWindowExW(
        WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        kCandidateWindowClass,
        L"HKStroke Candidates",
        WS_POPUP,
        0, 0, 10, 10,
        nullptr, nullptr, impl_->hinst, impl_.get());
    if (!impl_->hwnd) {
        return false;
    }

    impl_->scale = ui::QueryWindowScale(impl_->hwnd);
    impl_->UpdateBackdrop();
    impl_->created = true;
    return true;
}

void CandidateWindow::Destroy() {
    if (!impl_) return;
    impl_->DiscardRenderTarget();
    if (impl_->hwnd) {
        DestroyWindow(impl_->hwnd);
        impl_->hwnd = nullptr;
    }
    impl_->visible = false;
    impl_->created = false;
    impl_->hover_index = -1;
    impl_->hover_nav = 0;
}

bool CandidateWindow::IsCreated() const noexcept {
    return impl_ && impl_->created && impl_->hwnd != nullptr;
}

void CandidateWindow::ApplySettings(const AppSettings& settings) {
    if (!impl_) return;
    impl_->settings = settings;
    impl_->UpdateBackdrop();
    if (impl_->visible) {
        impl_->Relayout();
        int px_w = std::max(1, static_cast<int>(std::ceil(impl_->layout.width * impl_->scale)));
        int px_h = std::max(1, static_cast<int>(std::ceil(impl_->layout.height * impl_->scale)));
        SetWindowPos(impl_->hwnd, HWND_TOPMOST, 0, 0, px_w, px_h,
                     SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        InvalidateRect(impl_->hwnd, nullptr, FALSE);
    }
}

void CandidateWindow::UpdateState(const CandidateViewState& state) {
    if (!impl_) return;
    impl_->state = state;
    impl_->hover_index = -1;
    impl_->hover_nav = 0;
    if (state.mode == CandidateMode::Hidden || state.candidates.empty()) {
        Hide();
        return;
    }
    impl_->Relayout();
    if (impl_->visible && impl_->hwnd) {
        int px_w = std::max(1, static_cast<int>(std::ceil(impl_->layout.width * impl_->scale)));
        int px_h = std::max(1, static_cast<int>(std::ceil(impl_->layout.height * impl_->scale)));
        SetWindowPos(impl_->hwnd, HWND_TOPMOST, 0, 0, px_w, px_h,
                     SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        InvalidateRect(impl_->hwnd, nullptr, FALSE);
    }
}

void CandidateWindow::ShowAtCaret(const RECT& caret_rect) {
    if (!impl_ || !impl_->created || !impl_->hwnd) return;
    if (impl_->state.mode == CandidateMode::Hidden || impl_->state.candidates.empty()) {
        Hide();
        return;
    }

    impl_->scale = ui::QueryWindowScale(impl_->hwnd);
    impl_->Relayout();
    int px_w = std::max(1, static_cast<int>(std::ceil(impl_->layout.width * impl_->scale)));
    int px_h = std::max(1, static_cast<int>(std::ceil(impl_->layout.height * impl_->scale)));

    RECT anchor = caret_rect;
    if (anchor.left == 0 && anchor.top == 0 && anchor.right == 0 && anchor.bottom == 0) {
        POINT pt{};
        GetCursorPos(&pt);
        anchor = { pt.x, pt.y, pt.x + 1, pt.y + 20 };
    }

    HMONITOR mon = MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    const RECT& work = mi.rcWork;

    int gap = static_cast<int>(std::round(6.0f * impl_->scale));
    int x = anchor.left;
    int y = anchor.bottom + gap;

    // Flip above caret if overflowing bottom of work area
    if (y + px_h > work.bottom) {
        int above = anchor.top - px_h - gap;
        y = (above >= work.top) ? above : (work.bottom - px_h);
    }
    // Unconditionally clamp X and Y within the monitor work area (safe for negative/extreme coords).
    const int max_x = std::max<int>(work.left, work.right - px_w);
    const int max_y = std::max<int>(work.top, work.bottom - px_h);
    x = std::clamp<int>(x, work.left, max_x);
    y = std::clamp<int>(y, work.top, max_y);

    impl_->UpdateBackdrop();
    impl_->visible = true;
    SetWindowPos(impl_->hwnd, HWND_TOPMOST, x, y, px_w, px_h,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
    InvalidateRect(impl_->hwnd, nullptr, FALSE);
}

void CandidateWindow::Hide() {
    if (!impl_) return;
    impl_->visible = false;
    impl_->hover_index = -1;
    impl_->hover_nav = 0;
    if (impl_->hwnd) {
        ShowWindow(impl_->hwnd, SW_HIDE);
    }
}

bool CandidateWindow::IsVisible() const noexcept {
    return impl_ && impl_->visible;
}

void CandidateWindow::SetCallbacks(SelectCallback on_select, PageCallback on_page) {
    if (!impl_) return;
    impl_->on_select = std::move(on_select);
    impl_->on_page = std::move(on_page);
}

HWND CandidateWindow::GetHwnd() const noexcept {
    return impl_ ? impl_->hwnd : nullptr;
}

bool CandidateWindow::RenderToPng(const CandidateViewState& state,
                                  const AppSettings& settings,
                                  const std::wstring& output_png_path) {
    if (output_png_path.empty()) return false;

    HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool need_uninit = SUCCEEDED(com_hr);

    SharedDWriteResources local_res;
    if (!local_res.EnsureFormats(settings.font_size_pt)) {
        if (need_uninit) CoUninitialize();
        return false;
    }

    PanelLayout lay = ComputePanelLayout(local_res, state, settings);
    const float margin = 36.0f;
    const float scale = 1.5f; // Crisp 1.5x HiDPI render for inspection
    const UINT px_w = static_cast<UINT>(std::ceil((lay.width + margin * 2.0f) * scale));
    const UINT px_h = static_cast<UINT>(std::ceil((lay.height + margin * 2.0f) * scale));

    IWICImagingFactory* wic = nullptr;
    IWICBitmap* bitmap = nullptr;
    ID2D1RenderTarget* rt = nullptr;
    bool ok = false;

    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&wic));
    if (SUCCEEDED(hr)) {
        hr = wic->CreateBitmap(px_w, px_h, GUID_WICPixelFormat32bppPBGRA,
                               WICBitmapCacheOnDemand, &bitmap);
    }
    if (SUCCEEDED(hr)) {
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            scale * 96.0f, scale * 96.0f);
        hr = local_res.d2d_factory->CreateWicBitmapRenderTarget(bitmap, props, &rt);
    }

    if (SUCCEEDED(hr) && rt) {
        const bool is_dark = ui::ResolveIsDark(settings.theme);
        // Simulate real Win11 frosted backdrop in headless PNG so translucency & corners are visible.
        ui::Palette pal = ui::MakePalette(is_dark, settings.opacity_percent, settings.use_acrylic);

        rt->BeginDraw();

        // Rich subtle Win11 gradient backdrop simulating underlying editor/desktop
        ID2D1GradientStopCollection* stops = nullptr;
        D2D1_GRADIENT_STOP gs[3]{};
        if (is_dark) {
            gs[0] = { 0.0f, D2D1::ColorF(0.08f, 0.11f, 0.19f, 1.0f) };
            gs[1] = { 0.5f, D2D1::ColorF(0.11f, 0.15f, 0.25f, 1.0f) };
            gs[2] = { 1.0f, D2D1::ColorF(0.16f, 0.11f, 0.22f, 1.0f) };
        } else {
            gs[0] = { 0.0f, D2D1::ColorF(0.84f, 0.89f, 0.97f, 1.0f) };
            gs[1] = { 0.5f, D2D1::ColorF(0.92f, 0.94f, 0.98f, 1.0f) };
            gs[2] = { 1.0f, D2D1::ColorF(0.89f, 0.85f, 0.95f, 1.0f) };
        }
        if (SUCCEEDED(rt->CreateGradientStopCollection(gs, 3, &stops))) {
            ID2D1LinearGradientBrush* grad = nullptr;
            if (SUCCEEDED(rt->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(
                        D2D1::Point2F(0.0f, 0.0f),
                        D2D1::Point2F(lay.width + margin * 2.0f, lay.height + margin * 2.0f)),
                    stops, &grad))) {
                rt->FillRectangle(D2D1::RectF(0.0f, 0.0f, lay.width + margin * 2.0f, lay.height + margin * 2.0f), grad);
                grad->Release();
            }
            stops->Release();
        }

        // Faint ambient glowing orbs behind glass to showcase Acrylic translucency
        ID2D1SolidColorBrush* fx = nullptr;
        if (SUCCEEDED(rt->CreateSolidColorBrush(
                is_dark ? D2D1::ColorF(0.20f, 0.55f, 0.95f, 0.20f)
                        : D2D1::ColorF(0.15f, 0.45f, 0.92f, 0.14f), &fx))) {
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(margin + lay.width * 0.22f, margin + lay.height * 0.30f), 90.0f, 55.0f), fx);
            fx->SetColor(is_dark ? D2D1::ColorF(0.65f, 0.30f, 0.92f, 0.18f)
                                 : D2D1::ColorF(0.68f, 0.36f, 0.88f, 0.12f));
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(margin + lay.width * 0.80f, margin + lay.height * 0.72f), 85.0f, 55.0f), fx);

            // Soft layered drop shadow underneath the floating panel
            for (int i = 5; i >= 1; --i) {
                float expand = static_cast<float>(i) * 2.6f;
                float alpha = is_dark ? 0.09f : 0.04f;
                fx->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, alpha));
                D2D1_RECT_F sr = D2D1::RectF(
                    margin - expand * 0.6f,
                    margin + 4.0f - expand * 0.2f,
                    margin + lay.width + expand * 0.6f,
                    margin + lay.height + 4.0f + expand * 0.9f);
                rt->FillRoundedRectangle(D2D1::RoundedRect(sr, lay.corner_radius + expand * 0.5f, lay.corner_radius + expand * 0.5f), fx);
            }
            fx->Release();
        }

        DrawCandidatePanel(rt, local_res, lay, state, pal, margin, margin, -1, 0);
        hr = rt->EndDraw();
        if (SUCCEEDED(hr)) {
            ok = SaveWicBitmapToPng(wic, bitmap, output_png_path);
        }
    }

    SafeRelease(rt);
    SafeRelease(bitmap);
    SafeRelease(wic);
    if (need_uninit) CoUninitialize();
    return ok;
}

} // namespace hkstroke
