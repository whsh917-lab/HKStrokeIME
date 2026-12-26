#include "candidate_window.h"
#include "ui_theme.h"
#include "../common/guids.h"

#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <cmath>

namespace hkstroke {
namespace {

constexpr UINT_PTR kToastTimerId = 1001;
constexpr UINT kToastDurationMs = 1100;
constexpr float kToastWidthDip = 58.0f;
constexpr float kToastHeightDip = 44.0f;

template <typename T>
void SafeRelease(T*& ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

} // namespace

struct ModeToast::Impl {
    HWND hwnd = nullptr;
    HINSTANCE hinst = nullptr;
    float scale = 1.0f;
    InputMode mode = InputMode::Chinese;
    AppSettings settings = AppSettings::MakeDefaults();

    ID2D1Factory* d2d_factory = nullptr;
    IDWriteFactory* dw_factory = nullptr;
    IDWriteTextFormat* fmt_glyph = nullptr;
    ID2D1HwndRenderTarget* rt = nullptr;

    ~Impl() {
        SafeRelease(rt);
        SafeRelease(fmt_glyph);
        SafeRelease(dw_factory);
        SafeRelease(d2d_factory);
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
        wc.lpszClassName = kModeWindowClass;
        if (RegisterClassExW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            registered = true;
            return true;
        }
        return false;
    }

    bool EnsureResources() {
        if (!d2d_factory && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d_factory))) {
            return false;
        }
        if (!dw_factory && FAILED(DWriteCreateFactory(
                DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(&dw_factory)))) {
            return false;
        }
        if (!fmt_glyph) {
            if (FAILED(dw_factory->CreateTextFormat(
                    L"Microsoft JhengHei UI", nullptr, DWRITE_FONT_WEIGHT_BOLD,
                    DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                    22.0f, L"zh-HK", &fmt_glyph))) {
                return false;
            }
            fmt_glyph->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            fmt_glyph->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        if (!rt && hwnd) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            D2D1_SIZE_U sz = D2D1::SizeU(
                static_cast<UINT32>(std::max<LONG>(1, rc.right - rc.left)),
                static_cast<UINT32>(std::max<LONG>(1, rc.bottom - rc.top)));
            D2D1_RENDER_TARGET_PROPERTIES rtp = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                scale * 96.0f, scale * 96.0f);
            D2D1_HWND_RENDER_TARGET_PROPERTIES hrtp = D2D1::HwndRenderTargetProperties(
                hwnd, sz, D2D1_PRESENT_OPTIONS_NONE);
            if (FAILED(d2d_factory->CreateHwndRenderTarget(rtp, hrtp, &rt))) {
                return false;
            }
        }
        return rt != nullptr;
    }

    void Paint() {
        if (!hwnd || !EnsureResources()) return;
        int px_w = std::max(1, static_cast<int>(std::ceil(kToastWidthDip * scale)));
        int px_h = std::max(1, static_cast<int>(std::ceil(kToastHeightDip * scale)));
        rt->Resize(D2D1::SizeU(static_cast<UINT32>(px_w), static_cast<UINT32>(px_h)));
        rt->SetDpi(scale * 96.0f, scale * 96.0f);

        const bool is_dark = ui::ResolveIsDark(settings.theme);
        ui::Palette pal = ui::MakePalette(is_dark, settings.opacity_percent, settings.use_acrylic);
        const bool is_zh = (mode == InputMode::Chinese);

        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

        ID2D1SolidColorBrush* brush = nullptr;
        if (SUCCEEDED(rt->CreateSolidColorBrush(pal.panel_bg, &brush)) && brush) {
            D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
                D2D1::RectF(0.5f, 0.5f, kToastWidthDip - 0.5f, kToastHeightDip - 0.5f),
                12.0f, 12.0f);
            brush->SetColor(pal.panel_bg);
            rt->FillRoundedRectangle(rr, brush);

            brush->SetColor(is_zh ? pal.item_selected_border : pal.panel_border);
            rt->DrawRoundedRectangle(rr, brush, 1.25f);

            const wchar_t* label = is_zh ? L"\u4E2D" : L"\u82F1"; // 中 / 英
            brush->SetColor(is_zh ? pal.accent : pal.candidate_text);
            rt->DrawTextW(label, 1, fmt_glyph,
                          D2D1::RectF(0.0f, 0.0f, kToastWidthDip, kToastHeightDip - 1.0f),
                          brush);
            brush->Release();
        }

        HRESULT hr = rt->EndDraw();
        if (hr == D2DERR_RECREATE_TARGET) {
            SafeRelease(rt);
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
            case WM_TIMER:
                if (wparam == kToastTimerId) {
                    KillTimer(hwnd, kToastTimerId);
                    ShowWindow(hwnd, SW_HIDE);
                }
                return 0;
            default:
                return DefWindowProcW(hwnd, msg, wparam, lparam);
        }
    }
};

ModeToast::ModeToast() : impl_(std::make_unique<Impl>()) {}
ModeToast::~ModeToast() { Destroy(); }

bool ModeToast::Create(HINSTANCE hinstance) {
    if (!impl_) return false;
    if (impl_->hwnd) return true;

    impl_->hinst = hinstance ? hinstance : GetModuleHandleW(nullptr);
    if (!Impl::EnsureWindowClass(impl_->hinst)) return false;

    impl_->hwnd = CreateWindowExW(
        WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        kModeWindowClass,
        L"HKStroke Mode",
        WS_POPUP,
        0, 0, 58, 44,
        nullptr, nullptr, impl_->hinst, impl_.get());
    if (!impl_->hwnd) return false;

    impl_->scale = ui::QueryWindowScale(impl_->hwnd);
    bool is_dark = ui::ResolveIsDark(impl_->settings.theme);
    ui::ApplyWin11WindowAttributes(impl_->hwnd, is_dark, impl_->settings.use_acrylic, true);
    return true;
}

void ModeToast::Destroy() {
    if (!impl_) return;
    SafeRelease(impl_->rt);
    if (impl_->hwnd) {
        KillTimer(impl_->hwnd, kToastTimerId);
        DestroyWindow(impl_->hwnd);
        impl_->hwnd = nullptr;
    }
}

void ModeToast::ApplySettings(const AppSettings& settings) {
    if (!impl_) return;
    impl_->settings = settings;
    if (impl_->hwnd) {
        bool is_dark = ui::ResolveIsDark(settings.theme);
        ui::ApplyWin11WindowAttributes(impl_->hwnd, is_dark, settings.use_acrylic, true);
    }
}

void ModeToast::ShowMode(InputMode mode, const RECT& anchor_rect) {
    if (!impl_ || !impl_->hwnd) return;
    if (!impl_->settings.show_mode_toast) {
        Hide();
        return;
    }

    impl_->mode = mode;
    impl_->scale = ui::QueryWindowScale(impl_->hwnd);
    int px_w = std::max(1, static_cast<int>(std::ceil(kToastWidthDip * impl_->scale)));
    int px_h = std::max(1, static_cast<int>(std::ceil(kToastHeightDip * impl_->scale)));

    RECT anchor = anchor_rect;
    if (anchor.left == 0 && anchor.top == 0 && anchor.right == 0 && anchor.bottom == 0) {
        POINT pt{};
        GetCursorPos(&pt);
        anchor = { pt.x, pt.y, pt.x + 1, pt.y + 1 };
    }

    HMONITOR mon = MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    const RECT& work = mi.rcWork;

    int x = anchor.left + 8;
    int y = anchor.top - px_h - 10;
    if (y < work.top) y = anchor.bottom + 10;
    const int max_x = std::max<int>(work.left, work.right - px_w);
    const int max_y = std::max<int>(work.top, work.bottom - px_h);
    x = std::clamp<int>(x, work.left, max_x);
    y = std::clamp<int>(y, work.top, max_y);

    bool is_dark = ui::ResolveIsDark(impl_->settings.theme);
    ui::ApplyWin11WindowAttributes(impl_->hwnd, is_dark, impl_->settings.use_acrylic, true);

    KillTimer(impl_->hwnd, kToastTimerId);
    SetWindowPos(impl_->hwnd, HWND_TOPMOST, x, y, px_w, px_h,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
    InvalidateRect(impl_->hwnd, nullptr, FALSE);
    SetTimer(impl_->hwnd, kToastTimerId, kToastDurationMs, nullptr);
}

void ModeToast::Hide() {
    if (!impl_ || !impl_->hwnd) return;
    KillTimer(impl_->hwnd, kToastTimerId);
    ShowWindow(impl_->hwnd, SW_HIDE);
}

} // namespace hkstroke
