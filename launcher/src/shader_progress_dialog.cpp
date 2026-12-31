#include "shader_progress_dialog.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <objidl.h>

#include <algorithm>
namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus
#include <gdiplus.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

namespace acfa_launcher {
namespace {

constexpr wchar_t kDialogClassName[] = L"AcfaShaderProgressDialogClass";
constexpr int kDlgLogicalW = 528;
constexpr int kDlgLogicalH = 266;

constexpr UINT kMsgCompileProgress = WM_APP + 20;
constexpr UINT kMsgCompileComplete = WM_APP + 21;

constexpr UINT_PTR kTimerTick = 1;
constexpr UINT_PTR kTimerAutoClose = 2;
constexpr UINT_PTR kBtnSubclassId = 10;

constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
constexpr DWORD kDwmwaUseImmersiveDarkModeFallback = 19;

constexpr WORD kIdBtnCancel = 2001;

// Armored Core: For Answer Industrial Dark Gunmetal & Amber Palette
constexpr COLORREF kColorBg = RGB(0x14, 0x17, 0x1C);
constexpr COLORREF kColorCardBg = RGB(0x0F, 0x13, 0x1A);
constexpr COLORREF kColorCardBorder = RGB(0x3E, 0x4A, 0x5C);
constexpr COLORREF kColorTrackBg = RGB(0x0A, 0x0D, 0x12);
constexpr COLORREF kColorTrackBorder = RGB(0x32, 0x3C, 0x4B);
constexpr COLORREF kColorText = RGB(0xE6, 0xEC, 0xF2);
constexpr COLORREF kColorMuted = RGB(0x98, 0xA6, 0xB6);
constexpr COLORREF kColorAmber = RGB(0xE0, 0x8A, 0x2E);
constexpr COLORREF kColorAmberBright = RGB(0xF0, 0x9C, 0x3E);
constexpr COLORREF kColorAmberDeep = RGB(0xC6, 0x74, 0x1E);
constexpr COLORREF kColorGreen = RGB(0x38, 0xC1, 0x72);
constexpr COLORREF kColorGreenDeep = RGB(0x25, 0x8F, 0x52);
constexpr COLORREF kColorError = RGB(0xE0, 0x52, 0x52);
constexpr COLORREF kColorErrorBg = RGB(0x24, 0x14, 0x17);
constexpr COLORREF kColorErrorBorder = RGB(0x8A, 0x32, 0x36);
constexpr COLORREF kColorSecondary = RGB(0x25, 0x2D, 0x38);
constexpr COLORREF kColorSecondaryHover = RGB(0x32, 0x3C, 0x4B);
constexpr COLORREF kColorSecondaryPressed = RGB(0x1C, 0x22, 0x2B);
constexpr COLORREF kColorSecondaryBorder = RGB(0x46, 0x53, 0x67);
constexpr COLORREF kColorDisabledBg = RGB(0x1E, 0x24, 0x2E);
constexpr COLORREF kColorDisabledBorder = RGB(0x2E, 0x36, 0x44);
constexpr COLORREF kColorDisabledText = RGB(0x62, 0x6E, 0x7E);

std::wstring Utf8ToWide(const std::string& utf8) {
  if (utf8.empty()) {
    return {};
  }
  const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(),
                                         static_cast<int>(utf8.size()), nullptr, 0);
  if (needed <= 0) {
    return {};
  }
  std::wstring out(static_cast<size_t>(needed), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
  return out;
}

std::wstring FormatWithCommas(uint32_t value) {
  const std::wstring raw = std::to_wstring(value);
  std::wstring out;
  const size_t len = raw.size();
  for (size_t i = 0; i < len; ++i) {
    if (i > 0 && ((len - i) % 3) == 0) {
      out.push_back(L',');
    }
    out.push_back(raw[i]);
  }
  return out;
}

std::wstring FormatElapsed(uint64_t total_seconds) {
  const uint64_t mins = total_seconds / 60;
  const uint64_t secs = total_seconds % 60;
  wchar_t buf[32]{};
  swprintf_s(buf, L"%02llu:%02llu", static_cast<unsigned long long>(mins),
             static_cast<unsigned long long>(secs));
  return buf;
}

Gdiplus::Color ToGdip(COLORREF c, BYTE alpha = 255) {
  return Gdiplus::Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c));
}

void BuildRoundedRect(Gdiplus::GraphicsPath& path,
                      Gdiplus::REAL x,
                      Gdiplus::REAL y,
                      Gdiplus::REAL w,
                      Gdiplus::REAL h,
                      Gdiplus::REAL r) {
  const Gdiplus::REAL d = (std::min)(r * 2.0f, (std::min)(w, h));
  if (d <= 0.0f) {
    path.AddRectangle(Gdiplus::RectF(x, y, w, h));
    return;
  }
  path.AddArc(x, y, d, d, 180.0f, 90.0f);
  path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
  path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
  path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
  path.CloseFigure();
}

void FillAndStrokeRoundRect(Gdiplus::Graphics& g,
                            Gdiplus::REAL x,
                            Gdiplus::REAL y,
                            Gdiplus::REAL w,
                            Gdiplus::REAL h,
                            Gdiplus::REAL radius,
                            const Gdiplus::Color& fill,
                            const Gdiplus::Color& border,
                            Gdiplus::REAL border_w = 1.0f) {
  Gdiplus::GraphicsPath path;
  BuildRoundedRect(path, x + 0.5f, y + 0.5f, w - 1.0f, h - 1.0f, radius);
  Gdiplus::SolidBrush brush(fill);
  g.FillPath(&brush, &path);
  if (border.GetA() > 0 && border_w > 0.0f) {
    Gdiplus::Pen pen(border, border_w);
    g.DrawPath(&pen, &path);
  }
}

enum class ModalPhase {
  kRunning,
  kCancelling,
  kSucceeded,
  kFailed,
};

struct DialogState {
  HINSTANCE instance = nullptr;
  UINT dpi = 96;
  HWND hwnd = nullptr;
  HWND btn_cancel = nullptr;
  bool btn_hovered = false;

  const ResolvedPaths* paths = nullptr;
  const LauncherSettings* settings = nullptr;
  bool force = false;
  ShaderCompileMode mode = ShaderCompileMode::kShadersOnly;

  std::wstring gpu_subtitle;
  std::wstring stage_text = L"Initializing D3D12 shader compiler...";
  std::wstring detail_text = L"Preparing shader extraction, tessellation & pipeline library";
  std::wstring error_text;

  uint32_t progress_done = 0;
  uint32_t progress_total = 0;
  double displayed_fraction = 0.0;
  double target_fraction = 0.0;
  double shimmer_phase = 0.0;

  std::chrono::steady_clock::time_point start_time = std::chrono::steady_clock::now();
  uint64_t frozen_elapsed_secs = 0;

  ModalPhase phase = ModalPhase::kRunning;
  bool done = false;
  ShaderProgressDialogResult outcome;

  ShaderCompilerRunner runner;

  HBRUSH bg_brush = nullptr;
  HFONT font_title = nullptr;
  HFONT font_subtitle = nullptr;
  HFONT font_stage = nullptr;
  HFONT font_detail = nullptr;
  HFONT font_pct = nullptr;
  HFONT font_button = nullptr;

  int Scale(int logical_px) const {
    return MulDiv(logical_px, static_cast<int>(dpi), 96);
  }

  RECT ScaleRect(int x, int y, int w, int h) const {
    RECT r{};
    r.left = Scale(x);
    r.top = Scale(y);
    r.right = Scale(x + w);
    r.bottom = Scale(y + h);
    return r;
  }

  void CreateResources() {
    bg_brush = CreateSolidBrush(kColorBg);
    auto make_font = [this](int pt, int weight, const wchar_t* face) -> HFONT {
      const int px = -MulDiv(pt, static_cast<int>(dpi), 72);
      return CreateFontW(px, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                         OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                         DEFAULT_PITCH | FF_SWISS, face);
    };
    font_title = make_font(12, FW_BOLD, L"Segoe UI Semibold");
    font_subtitle = make_font(8, FW_NORMAL, L"Segoe UI");
    font_stage = make_font(9, FW_SEMIBOLD, L"Segoe UI Semibold");
    font_detail = make_font(8, FW_NORMAL, L"Segoe UI");
    font_pct = make_font(10, FW_BOLD, L"Segoe UI Semibold");
    font_button = make_font(9, FW_SEMIBOLD, L"Segoe UI Semibold");
  }

  void DestroyResources() {
    auto del = [](auto& obj) {
      if (obj) {
        DeleteObject(obj);
        obj = nullptr;
      }
    };
    del(bg_brush);
    del(font_title);
    del(font_subtitle);
    del(font_stage);
    del(font_detail);
    del(font_pct);
    del(font_button);
  }
};

LRESULT CALLBACK CancelBtnSubclassProc(HWND hwnd,
                                       UINT msg,
                                       WPARAM wparam,
                                       LPARAM lparam,
                                       UINT_PTR subclass_id,
                                       DWORD_PTR ref_data) {
  auto* st = reinterpret_cast<DialogState*>(ref_data);
  if (st) {
    switch (msg) {
      case WM_MOUSEMOVE:
        if (!st->btn_hovered) {
          st->btn_hovered = true;
          TRACKMOUSEEVENT tme{};
          tme.cbSize = sizeof(tme);
          tme.dwFlags = TME_LEAVE;
          tme.hwndTrack = hwnd;
          TrackMouseEvent(&tme);
          InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
      case WM_MOUSELEAVE:
        if (st->btn_hovered) {
          st->btn_hovered = false;
          InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
      case WM_NCDESTROY:
        RemoveWindowSubclass(hwnd, &CancelBtnSubclassProc, subclass_id);
        break;
      default:
        break;
    }
  }
  return DefSubclassProc(hwnd, msg, wparam, lparam);
}

void PaintDialog(DialogState* st) {
  PAINTSTRUCT ps{};
  HDC hdc = BeginPaint(st->hwnd, &ps);
  RECT client{};
  GetClientRect(st->hwnd, &client);

  HDC mem_dc = CreateCompatibleDC(hdc);
  HBITMAP mem_bmp = CreateCompatibleBitmap(hdc, client.right, client.bottom);
  HGDIOBJ old_bmp = SelectObject(mem_dc, mem_bmp);

  FillRect(mem_dc, &client, st->bg_brush);

  Gdiplus::Graphics g(mem_dc);
  g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
  g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);

  // Subtle radial warm amber glow behind top header
  {
    Gdiplus::GraphicsPath glow_path;
    glow_path.AddEllipse(static_cast<Gdiplus::REAL>(st->Scale(-40)),
                         static_cast<Gdiplus::REAL>(st->Scale(-90)),
                         static_cast<Gdiplus::REAL>(st->Scale(440)),
                         static_cast<Gdiplus::REAL>(st->Scale(210)));
    Gdiplus::PathGradientBrush pgb(&glow_path);
    const Gdiplus::Color center =
        (st->phase == ModalPhase::kSucceeded)
            ? Gdiplus::Color(36, 0x38, 0xC1, 0x72)
            : (st->phase == ModalPhase::kFailed ? Gdiplus::Color(34, 0xE0, 0x52, 0x52)
                                                : Gdiplus::Color(38, 0xE0, 0x8A, 0x2E));
    pgb.SetCenterColor(center);
    Gdiplus::Color edge[1] = {Gdiplus::Color(0, center.GetR(), center.GetG(), center.GetB())};
    int count = 1;
    pgb.SetSurroundColors(edge, &count);
    g.FillPath(&pgb, &glow_path);
  }

  // Top 2px amber (or green/crimson) accent strip
  {
    const Gdiplus::Color strip_left =
        (st->phase == ModalPhase::kSucceeded)
            ? ToGdip(kColorGreenDeep, 240)
            : (st->phase == ModalPhase::kFailed ? ToGdip(kColorError, 240)
                                                : ToGdip(kColorAmberDeep, 240));
    const Gdiplus::Color strip_right =
        (st->phase == ModalPhase::kSucceeded)
            ? ToGdip(kColorGreen, 255)
            : (st->phase == ModalPhase::kFailed ? ToGdip(kColorError, 255)
                                                : ToGdip(kColorAmberBright, 255));
    Gdiplus::LinearGradientBrush strip(
        Gdiplus::Point(0, 0), Gdiplus::Point(client.right, 0), strip_left, strip_right);
    g.FillRectangle(&strip, 0, 0, client.right, (std::max)(2, st->Scale(2)));
  }

  // Main gunmetal inner card
  FillAndStrokeRoundRect(g, static_cast<Gdiplus::REAL>(st->Scale(18)),
                         static_cast<Gdiplus::REAL>(st->Scale(76)),
                         static_cast<Gdiplus::REAL>(st->Scale(kDlgLogicalW - 36)),
                         static_cast<Gdiplus::REAL>(st->Scale(124)),
                         static_cast<Gdiplus::REAL>(st->Scale(10)),
                         ToGdip(kColorCardBg, 245), ToGdip(kColorCardBorder, 210), 1.0f);

  SetBkMode(mem_dc, TRANSPARENT);

  // Title
  SelectObject(mem_dc, st->font_title);
  SetTextColor(mem_dc, kColorText);
  RECT title_rc = st->ScaleRect(20, 16, kDlgLogicalW - 40, 26);
  const bool pbr_only = (st->mode == ShaderCompileMode::kBakePbrOnly);
  const bool is_acvd = (st->paths && st->paths->game_id == GameId::kAcvd);
  const wchar_t* title_str = nullptr;
  if (st->phase == ModalPhase::kSucceeded) {
    title_str = pbr_only ? L"Neural PBR Textures Baked"
                         : (is_acvd ? L"AC: Verdict Day Shaders Compiled"
                                    : L"AC: For Answer Shaders Compiled");
  } else if (st->phase == ModalPhase::kFailed) {
    title_str = pbr_only ? L"Neural PBR Pre-bake Failed" : L"Shader Compilation Failed";
  } else {
    title_str = pbr_only ? (is_acvd ? L"Pre-baking AC: Verdict Day Neural PBR"
                                    : L"Pre-baking AC: For Answer Neural PBR")
                         : (is_acvd ? L"Compiling AC: Verdict Day Shaders"
                                    : L"Compiling AC: For Answer Shaders");
  }
  DrawTextW(mem_dc, title_str, -1, &title_rc,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

  // Subtitle: GPU name & driver version
  SelectObject(mem_dc, st->font_subtitle);
  SetTextColor(mem_dc, kColorMuted);
  RECT sub_rc = st->ScaleRect(20, 44, kDlgLogicalW - 40, 20);
  DrawTextW(mem_dc, st->gpu_subtitle.c_str(), -1, &sub_rc,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

  if (st->phase == ModalPhase::kFailed) {
    FillAndStrokeRoundRect(g, static_cast<Gdiplus::REAL>(st->Scale(32)),
                           static_cast<Gdiplus::REAL>(st->Scale(92)),
                           static_cast<Gdiplus::REAL>(st->Scale(kDlgLogicalW - 64)),
                           static_cast<Gdiplus::REAL>(st->Scale(92)),
                           static_cast<Gdiplus::REAL>(st->Scale(7)),
                           ToGdip(kColorErrorBg, 240), ToGdip(kColorErrorBorder, 230), 1.0f);

    SelectObject(mem_dc, st->font_stage);
    SetTextColor(mem_dc, kColorError);
    RECT err_hdr = st->ScaleRect(44, 100, kDlgLogicalW - 88, 20);
    DrawTextW(mem_dc, L"An error occurred while compiling shaders:", -1, &err_hdr,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    SelectObject(mem_dc, st->font_detail);
    SetTextColor(mem_dc, kColorText);
    RECT err_body = st->ScaleRect(44, 122, kDlgLogicalW - 88, 54);
    DrawTextW(mem_dc, st->error_text.c_str(), -1, &err_body,
              DT_LEFT | DT_TOP | DT_WORDBREAK | DT_END_ELLIPSIS | DT_NOPREFIX);
  } else {
    const int pct_int = (st->phase == ModalPhase::kSucceeded)
                            ? 100
                            : static_cast<int>(std::lround(st->displayed_fraction * 100.0));
    const std::wstring pct_str =
        (st->phase != ModalPhase::kSucceeded && st->progress_total == 0)
            ? L"..."
            : (std::to_wstring(std::clamp(pct_int, 0, 100)) + L"%");

    SelectObject(mem_dc, st->font_stage);
    SetTextColor(mem_dc, st->phase == ModalPhase::kSucceeded ? kColorGreen : kColorText);
    RECT stage_rc = st->ScaleRect(34, 92, kDlgLogicalW - 122, 22);
    DrawTextW(mem_dc, st->stage_text.c_str(), -1, &stage_rc,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    SelectObject(mem_dc, st->font_pct);
    SetTextColor(mem_dc, st->phase == ModalPhase::kSucceeded ? kColorGreen : kColorAmberBright);
    RECT pct_rc = st->ScaleRect(kDlgLogicalW - 92, 90, 58, 24);
    DrawTextW(mem_dc, pct_str.c_str(), -1, &pct_rc,
              DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    // Owner-drawn smooth progress bar
    const Gdiplus::REAL bar_x = static_cast<Gdiplus::REAL>(st->Scale(34));
    const Gdiplus::REAL bar_y = static_cast<Gdiplus::REAL>(st->Scale(124));
    const Gdiplus::REAL bar_w = static_cast<Gdiplus::REAL>(st->Scale(kDlgLogicalW - 68));
    const Gdiplus::REAL bar_h = static_cast<Gdiplus::REAL>(st->Scale(18));
    const Gdiplus::REAL bar_r = bar_h * 0.45f;

    FillAndStrokeRoundRect(g, bar_x, bar_y, bar_w, bar_h, bar_r, ToGdip(kColorTrackBg, 255),
                           ToGdip(kColorTrackBorder, 230), 1.0f);

    Gdiplus::GraphicsPath clip_path;
    BuildRoundedRect(clip_path, bar_x + 1.5f, bar_y + 1.5f, bar_w - 3.0f, bar_h - 3.0f,
                     (std::max)(2.0f, bar_r - 1.0f));
    const Gdiplus::GraphicsState gstate = g.Save();
    g.SetClip(&clip_path);

    if (st->phase == ModalPhase::kSucceeded) {
      Gdiplus::LinearGradientBrush fill_grad(
          Gdiplus::PointF(bar_x, bar_y), Gdiplus::PointF(bar_x + bar_w, bar_y),
          ToGdip(kColorGreenDeep, 255), ToGdip(kColorGreen, 255));
      g.FillRectangle(&fill_grad, bar_x + 1.0f, bar_y + 1.0f, bar_w - 2.0f, bar_h - 2.0f);
      Gdiplus::SolidBrush hi(Gdiplus::Color(55, 255, 255, 255));
      g.FillRectangle(&hi, bar_x + 1.0f, bar_y + 1.5f, bar_w - 2.0f, (bar_h - 3.0f) * 0.4f);
    } else if (st->progress_total == 0) {
      const Gdiplus::REAL seg_w = bar_w * 0.32f;
      const Gdiplus::REAL travel = bar_w + seg_w;
      const Gdiplus::REAL seg_x =
          bar_x - seg_w + static_cast<Gdiplus::REAL>(st->shimmer_phase) * travel;
      Gdiplus::LinearGradientBrush shimmer(
          Gdiplus::PointF(seg_x, bar_y), Gdiplus::PointF(seg_x + seg_w, bar_y),
          Gdiplus::Color(0, 0xE0, 0x8A, 0x2E), Gdiplus::Color(0, 0xE0, 0x8A, 0x2E));
      Gdiplus::Color colors[3] = {Gdiplus::Color(0, 0xE0, 0x8A, 0x2E),
                                  Gdiplus::Color(245, 0xF0, 0x9C, 0x3E),
                                  Gdiplus::Color(0, 0xE0, 0x8A, 0x2E)};
      Gdiplus::REAL positions[3] = {0.0f, 0.5f, 1.0f};
      shimmer.SetInterpolationColors(colors, positions, 3);
      g.FillRectangle(&shimmer, seg_x, bar_y + 1.0f, seg_w, bar_h - 2.0f);
    } else {
      const double frac = std::clamp(st->displayed_fraction, 0.0, 1.0);
      const Gdiplus::REAL fill_w = static_cast<Gdiplus::REAL>((bar_w - 2.0f) * frac);
      if (fill_w > 1.5f) {
        Gdiplus::LinearGradientBrush fill_grad(
            Gdiplus::PointF(bar_x, bar_y),
            Gdiplus::PointF(bar_x + (std::max)(fill_w, 10.0f), bar_y),
            ToGdip(kColorAmberDeep, 255), ToGdip(kColorAmberBright, 255));
        g.FillRectangle(&fill_grad, bar_x + 1.0f, bar_y + 1.0f, fill_w, bar_h - 2.0f);

        Gdiplus::SolidBrush hi(Gdiplus::Color(60, 0xFF, 0xE6, 0xBE));
        g.FillRectangle(&hi, bar_x + 1.0f, bar_y + 1.5f, fill_w, (bar_h - 3.0f) * 0.42f);

        const Gdiplus::REAL tip_w = (std::min)(static_cast<Gdiplus::REAL>(st->Scale(22)), fill_w);
        Gdiplus::LinearGradientBrush tip_grad(
            Gdiplus::PointF(bar_x + 1.0f + fill_w - tip_w, bar_y),
            Gdiplus::PointF(bar_x + 1.0f + fill_w, bar_y),
            Gdiplus::Color(0, 0xFF, 0xE2, 0xA8), Gdiplus::Color(150, 0xFF, 0xE2, 0xA8));
        g.FillRectangle(&tip_grad, bar_x + 1.0f + fill_w - tip_w, bar_y + 1.0f, tip_w,
                        bar_h - 2.0f);
      }
    }
    g.Restore(gstate);

    SelectObject(mem_dc, st->font_detail);
    SetTextColor(mem_dc, kColorMuted);
    RECT detail_rc = st->ScaleRect(34, 154, kDlgLogicalW - 68, 22);
    DrawTextW(mem_dc, st->detail_text.c_str(), -1, &detail_rc,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
  }

  uint64_t elapsed_secs = st->frozen_elapsed_secs;
  if (st->phase == ModalPhase::kRunning || st->phase == ModalPhase::kCancelling) {
    const auto now = std::chrono::steady_clock::now();
    elapsed_secs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(now - st->start_time).count());
  }
  const std::wstring elapsed_str = L"Elapsed: " + FormatElapsed(elapsed_secs);
  SelectObject(mem_dc, st->font_subtitle);
  SetTextColor(mem_dc, kColorMuted);
  RECT elapsed_rc = st->ScaleRect(20, 214, 240, 34);
  DrawTextW(mem_dc, elapsed_str.c_str(), -1, &elapsed_rc,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

  BitBlt(hdc, 0, 0, client.right, client.bottom, mem_dc, 0, 0, SRCCOPY);
  SelectObject(mem_dc, old_bmp);
  DeleteObject(mem_bmp);
  DeleteDC(mem_dc);
  EndPaint(st->hwnd, &ps);
}

void DrawCancelButton(DialogState* st, const DRAWITEMSTRUCT* dis) {
  const bool is_disabled = (dis->itemState & ODS_DISABLED) != 0;
  const bool is_pressed = (dis->itemState & ODS_SELECTED) != 0;
  const bool is_hovered = (!is_disabled && st->btn_hovered);

  HDC hdc = dis->hDC;
  RECT rc = dis->rcItem;
  FillRect(hdc, &rc, st->bg_brush);

  Gdiplus::Graphics g(hdc);
  g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

  Gdiplus::Color fill = ToGdip(kColorSecondary, 235);
  Gdiplus::Color border = ToGdip(kColorSecondaryBorder, 220);
  COLORREF text_color = kColorText;

  if (is_disabled) {
    fill = ToGdip(kColorDisabledBg, 210);
    border = ToGdip(kColorDisabledBorder, 200);
    text_color = kColorDisabledText;
  } else if (st->phase == ModalPhase::kFailed) {
    const COLORREF c = is_pressed ? RGB(0xB8, 0x3A, 0x3A)
                                  : (is_hovered ? RGB(0xEA, 0x62, 0x62) : kColorError);
    fill = ToGdip(c, 240);
    border = ToGdip(c, 255);
    text_color = RGB(0x10, 0x13, 0x18);
  } else {
    const COLORREF c =
        is_pressed ? kColorSecondaryPressed : (is_hovered ? kColorSecondaryHover : kColorSecondary);
    fill = ToGdip(c, 240);
    border = is_hovered ? ToGdip(kColorAmber, 210) : ToGdip(kColorSecondaryBorder, 220);
  }

  FillAndStrokeRoundRect(g, static_cast<Gdiplus::REAL>(rc.left), static_cast<Gdiplus::REAL>(rc.top),
                         static_cast<Gdiplus::REAL>(rc.right - rc.left),
                         static_cast<Gdiplus::REAL>(rc.bottom - rc.top),
                         static_cast<Gdiplus::REAL>(st->Scale(7)), fill, border, 1.0f);

  wchar_t buf[64]{};
  GetWindowTextW(dis->hwndItem, buf, 64);
  SetBkMode(hdc, TRANSPARENT);
  SetTextColor(hdc, text_color);
  HGDIOBJ old_font = SelectObject(hdc, st->font_button);
  DrawTextW(hdc, buf, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  SelectObject(hdc, old_font);
}

void RequestCancel(DialogState* st) {
  if (st->phase == ModalPhase::kFailed || st->phase == ModalPhase::kSucceeded) {
    st->done = true;
    return;
  }
  if (st->phase == ModalPhase::kCancelling) {
    return;
  }
  st->phase = ModalPhase::kCancelling;
  st->stage_text = L"Cancelling shader compilation...";
  st->detail_text = L"Stopping compiler process cleanly";
  if (st->btn_cancel) {
    SetWindowTextW(st->btn_cancel, L"Cancelling...");
    EnableWindow(st->btn_cancel, FALSE);
    InvalidateRect(st->btn_cancel, nullptr, FALSE);
  }
  InvalidateRect(st->hwnd, nullptr, FALSE);
  st->runner.Cancel();
}

LRESULT CALLBACK DialogWndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
  DialogState* st = nullptr;
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
    st = static_cast<DialogState*>(cs->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
    st->hwnd = hwnd;
  } else {
    st = reinterpret_cast<DialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  }
  if (!st) {
    return DefWindowProcW(hwnd, msg, wparam, lparam);
  }

  switch (msg) {
    case WM_CREATE: {
      BOOL dark = TRUE;
      if (FAILED(DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark)))) {
        DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkModeFallback, &dark, sizeof(dark));
      }

      st->CreateResources();
      st->btn_cancel = CreateWindowExW(
          0, L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
          st->Scale(kDlgLogicalW - 122), st->Scale(214), st->Scale(104), st->Scale(34), hwnd,
          reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnCancel)), st->instance, nullptr);
      SetWindowSubclass(st->btn_cancel, &CancelBtnSubclassProc, kBtnSubclassId,
                        reinterpret_cast<DWORD_PTR>(st));

      SetTimer(hwnd, kTimerTick, 50, nullptr);

      HWND target_hwnd = hwnd;
      const bool started = st->runner.Start(
          *st->paths, *st->settings, st->force,
          [target_hwnd](const ShaderCompileProgress& progress) {
            auto* copy = new ShaderCompileProgress(progress);
            if (!PostMessageW(target_hwnd, kMsgCompileProgress, 0,
                              reinterpret_cast<LPARAM>(copy))) {
              delete copy;
            }
          },
          [target_hwnd](const ShaderCompileResult& result) {
            auto* copy = new ShaderCompileResult(result);
            if (!PostMessageW(target_hwnd, kMsgCompileComplete, 0,
                              reinterpret_cast<LPARAM>(copy))) {
              delete copy;
            }
          },
          st->mode);

      if (!started) {
        const bool is_acvd = (st->paths && st->paths->game_id == GameId::kAcvd);
        st->phase = ModalPhase::kFailed;
        st->frozen_elapsed_secs = 0;
        st->error_text =
            is_acvd
                ? L"Could not start acvd_shader_compiler.exe. Verify that acvd_shader_compiler.exe "
                  L"exists alongside acvd.exe and that your game data folder is valid."
                : L"Could not start acfa_shader_compiler.exe. Verify that acfa_shader_compiler.exe "
                  L"exists alongside acfa.exe and that your game data folder is valid.";
        st->outcome.compiled_ok = false;
        st->outcome.compile_result.error = "Failed to start shader compiler process.";
        if (st->btn_cancel) {
          SetWindowTextW(st->btn_cancel, L"Close");
          EnableWindow(st->btn_cancel, TRUE);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    }

    case WM_ERASEBKGND:
      return 1;

    case WM_PAINT:
      PaintDialog(st);
      return 0;

    case WM_DRAWITEM: {
      const auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lparam);
      if (dis && dis->CtlType == ODT_BUTTON && dis->CtlID == kIdBtnCancel) {
        DrawCancelButton(st, dis);
        return TRUE;
      }
      break;
    }

    case WM_TIMER: {
      if (wparam == kTimerAutoClose) {
        KillTimer(hwnd, kTimerAutoClose);
        st->done = true;
        return 0;
      }
      if (wparam == kTimerTick) {
        if (st->phase == ModalPhase::kRunning) {
          if (st->progress_total == 0) {
            st->shimmer_phase += 0.032;
            if (st->shimmer_phase >= 1.0) {
              st->shimmer_phase -= 1.0;
            }
          } else {
            const double diff = st->target_fraction - st->displayed_fraction;
            if (std::abs(diff) > 0.002) {
              st->displayed_fraction += diff * 0.35;
            } else {
              st->displayed_fraction = st->target_fraction;
            }
          }
          InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
      }
      break;
    }

    case kMsgCompileProgress: {
      std::unique_ptr<ShaderCompileProgress> prog(
          reinterpret_cast<ShaderCompileProgress*>(lparam));
      if (prog && st->phase == ModalPhase::kRunning) {
        st->progress_done = prog->done;
        st->progress_total = prog->total;
        if (prog->total > 0) {
          st->target_fraction = std::clamp(
              static_cast<double>(prog->done) / static_cast<double>(prog->total), 0.0, 1.0);
        }

        std::wstring stage_w = Utf8ToWide(prog->stage);
        if (stage_w.empty()) {
          stage_w = L"Compiling shaders";
        }
        if (prog->total > 0) {
          st->stage_text = stage_w + L" (" + FormatWithCommas(prog->done) + L" / " +
                           FormatWithCommas(prog->total) + L")...";
        } else {
          st->stage_text = stage_w + L"...";
        }

        if (!prog->detail.empty()) {
          st->detail_text = Utf8ToWide(prog->detail);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    }

    case kMsgCompileComplete: {
      std::unique_ptr<ShaderCompileResult> res(reinterpret_cast<ShaderCompileResult*>(lparam));
      if (!res) {
        return 0;
      }
      const auto now = std::chrono::steady_clock::now();
      st->frozen_elapsed_secs = static_cast<uint64_t>(
          std::chrono::duration_cast<std::chrono::seconds>(now - st->start_time).count());
      st->outcome.compile_result = *res;

      if (res->cancelled || st->phase == ModalPhase::kCancelling) {
        st->outcome.compiled_ok = false;
        st->outcome.cancelled = true;
        st->done = true;
        return 0;
      }

      if (res->ok) {
        st->phase = ModalPhase::kSucceeded;
        st->displayed_fraction = 1.0;
        st->target_fraction = 1.0;
        st->outcome.compiled_ok = true;
        st->outcome.cancelled = false;
        if (st->mode == ShaderCompileMode::kBakePbrOnly) {
          st->stage_text = L"Neural PBR textures baked!";
          wchar_t summary_buf[256]{};
          swprintf_s(summary_buf, L"%s neural normals  \u2022  %s neural speculars baked",
                     FormatWithCommas(res->pbr_normals).c_str(),
                     FormatWithCommas(res->pbr_specs).c_str());
          st->detail_text = summary_buf;
        } else {
          st->stage_text = L"Shaders compiled!";
          wchar_t summary_buf[256]{};
          swprintf_s(summary_buf,
                     L"%s shaders  \u2022  %s pipelines (%s cached, %s new)  \u2022  %.1f MB",
                     FormatWithCommas(res->shaders).c_str(), FormatWithCommas(res->psos).c_str(),
                     FormatWithCommas(res->hits).c_str(), FormatWithCommas(res->compiled).c_str(),
                     res->plib_mb);
          st->detail_text = summary_buf;
        }

        if (st->btn_cancel) {
          SetWindowTextW(st->btn_cancel, L"Done");
          EnableWindow(st->btn_cancel, FALSE);
          InvalidateRect(st->btn_cancel, nullptr, FALSE);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        SetTimer(hwnd, kTimerAutoClose, 380, nullptr);
      } else {
        st->phase = ModalPhase::kFailed;
        st->outcome.compiled_ok = false;
        st->outcome.cancelled = false;
        st->error_text = res->error.empty() ? L"Shader compiler exited with an unknown error."
                                            : Utf8ToWide(res->error);
        if (st->btn_cancel) {
          SetWindowTextW(st->btn_cancel, L"Close");
          EnableWindow(st->btn_cancel, TRUE);
          InvalidateRect(st->btn_cancel, nullptr, FALSE);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    }

    case WM_COMMAND:
      if (LOWORD(wparam) == kIdBtnCancel && HIWORD(wparam) == BN_CLICKED) {
        RequestCancel(st);
        return 0;
      }
      break;

    case WM_CLOSE:
      RequestCancel(st);
      return 0;

    case WM_DESTROY:
      KillTimer(hwnd, kTimerTick);
      KillTimer(hwnd, kTimerAutoClose);
      st->DestroyResources();
      return 0;

    default:
      break;
  }

  return DefWindowProcW(hwnd, msg, wparam, lparam);
}

}  // namespace

ShaderProgressDialogResult ShaderProgressDialog::Run(HWND parent,
                                                     HINSTANCE instance,
                                                     UINT dpi,
                                                     const ResolvedPaths& paths,
                                                     const LauncherSettings& settings,
                                                     const GpuAdapterInfo& gpu,
                                                     bool force,
                                                     ShaderCompileMode mode) {
  static bool s_registered = false;
  if (!s_registered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &DialogWndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kDialogClassName;
    if (RegisterClassExW(&wc) != 0) {
      s_registered = true;
    }
  }

  DialogState state;
  state.instance = instance;
  state.dpi = dpi > 0 ? dpi : 96;
  state.paths = &paths;
  state.settings = &settings;
  state.force = force;
  state.mode = mode;
  const bool is_acvd = (paths.game_id == GameId::kAcvd);
  if (mode == ShaderCompileMode::kBakePbrOnly) {
    state.stage_text = L"Initializing Neural PBR Pre-baker...";
    state.detail_text = is_acvd
                            ? L"Scanning AC:VD textures for local DirectML normal & specular baking"
                            : L"Scanning AC:FA textures for local DirectML normal & specular baking";
  } else if (is_acvd) {
    state.detail_text = L"Preparing AC:VD shader extraction & D3D12 pipeline library";
  }

  if (gpu.valid && !gpu.name.empty()) {
    state.gpu_subtitle = Utf8ToWide(gpu.name);
    if (!gpu.driver_version_str.empty()) {
      state.gpu_subtitle += L"  \u2022  Driver " + Utf8ToWide(gpu.driver_version_str);
    }
  } else {
    state.gpu_subtitle = L"Direct3D 12 Pipeline Cache Precompiler";
  }

  constexpr DWORD kStyle = WS_POPUP | WS_CAPTION | WS_SYSMENU;
  RECT desired{0, 0, state.Scale(kDlgLogicalW), state.Scale(kDlgLogicalH)};
  AdjustWindowRectExForDpi(&desired, kStyle, FALSE, 0, state.dpi);
  const int dlg_w = desired.right - desired.left;
  const int dlg_h = desired.bottom - desired.top;

  RECT parent_rc{};
  GetWindowRect(parent, &parent_rc);
  int pos_x = parent_rc.left + ((parent_rc.right - parent_rc.left) - dlg_w) / 2;
  int pos_y = parent_rc.top + ((parent_rc.bottom - parent_rc.top) - dlg_h) / 2;

  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  HMONITOR mon = MonitorFromWindow(parent, MONITOR_DEFAULTTONEAREST);
  if (GetMonitorInfoW(mon, &mi)) {
    const RECT& wa = mi.rcWork;
    if (pos_x + dlg_w > wa.right) pos_x = wa.right - dlg_w;
    if (pos_y + dlg_h > wa.bottom) pos_y = wa.bottom - dlg_h;
    if (pos_x < wa.left) pos_x = wa.left;
    if (pos_y < wa.top) pos_y = wa.top;
  }

  const wchar_t* dlg_caption =
      (mode == ShaderCompileMode::kBakePbrOnly)
          ? (is_acvd ? L"Pre-baking AC: Verdict Day Neural PBR"
                     : L"Pre-baking AC: For Answer Neural PBR")
          : (is_acvd ? L"Compiling AC: Verdict Day Shaders"
                     : L"Compiling AC: For Answer Shaders");
  HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, kDialogClassName,
                             dlg_caption, kStyle, pos_x, pos_y, dlg_w,
                             dlg_h, parent, nullptr, instance, &state);
  if (!dlg) {
    return state.outcome;
  }

  EnableWindow(parent, FALSE);
  ShowWindow(dlg, SW_SHOW);
  UpdateWindow(dlg);

  MSG msg{};
  while (!state.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
    if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
      RequestCancel(&state);
      continue;
    }
    if (!IsDialogMessageW(dlg, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
  if (msg.message == WM_QUIT) {
    PostQuitMessage(static_cast<int>(msg.wParam));
  }

  state.runner.StopAndJoin();

  // Drain any queued worker progress/completion messages before destroying the dialog so their
  // heap-allocated payloads never leak.
  MSG drain{};
  while (PeekMessageW(&drain, dlg, kMsgCompileProgress, kMsgCompileComplete, PM_REMOVE)) {
    if (drain.message == kMsgCompileProgress) {
      delete reinterpret_cast<ShaderCompileProgress*>(drain.lParam);
    } else if (drain.message == kMsgCompileComplete) {
      delete reinterpret_cast<ShaderCompileResult*>(drain.lParam);
    }
  }

  EnableWindow(parent, TRUE);
  DestroyWindow(dlg);
  SetForegroundWindow(parent);

  return state.outcome;
}

}  // namespace acfa_launcher
