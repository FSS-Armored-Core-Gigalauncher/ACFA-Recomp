#include "launcher_window.h"

#include "acfa_save_paths.h"
#include "shader_progress_dialog.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <objidl.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <uxtheme.h>
#include <vssym32.h>
#include <windowsx.h>

#include <algorithm>
namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus
#include <gdiplus.h>

#include <memory>
#include <string>
#include <vector>

namespace acfa_launcher {
namespace {

constexpr wchar_t kWindowClassName[] = L"AcfaPcPortLauncherWindow";
constexpr wchar_t kWindowTitle[] = L"AC: For Answer PC Remaster Launcher";

// Top game-selector tab bar (Armored Core 4 / For Answer / V / Verdict Day).
constexpr int kTabBarH = 58;
constexpr int kTabStripMarginX = 8;
constexpr int kTabGap = 4;
constexpr int kTabTop = 4;
constexpr int kTabH = kTabBarH - kTabTop;
constexpr int kTabW = 223;
constexpr int kPageTop = kTabBarH;

// Sized to cleanly fit the top game tab bar plus all 13 Graphics & Display rows,
// checkboxes, and Shader Cache card.
constexpr int kClientLogicalW = 920;
constexpr int kClientLogicalH = 726 + kPageTop;

constexpr UINT kMsgExtractProgress = WM_APP + 1;
constexpr UINT kMsgExtractComplete = WM_APP + 2;
constexpr UINT kMsgUpdateCheckComplete = WM_APP + 3;
constexpr UINT kMsgUpdateProgress = WM_APP + 4;
constexpr UINT kMsgUpdatePrepareComplete = WM_APP + 5;
constexpr UINT kMsgReleaseListComplete = WM_APP + 6;
constexpr UINT kMsgGameExited = WM_APP + 7;

constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
constexpr DWORD kDwmwaUseImmersiveDarkModeFallback = 19;

constexpr UINT_PTR kButtonSubclassId = 1;
constexpr UINT_PTR kLowLatencyListSubclassId = 2;

// Control IDs (strictly unique across all controls)
enum ControlId : WORD {
  kIdTabAc4 = 901,
  kIdTabAcfa = 902,
  kIdTabAcv = 903,
  kIdTabAcvd = 904,
  kIdEditGamePath = 1001,
  kIdBtnBrowseIso = 1002,
  kIdBtnBrowseFolder = 1003,
  kIdBtnExtract = 1004,
  kIdComboResolution = 1101,
  kIdComboUpscaling = 1102,
  kIdComboUpscalingMode = 1103,
  kIdComboAa = 1104,
  kIdComboAo = 1105,
  kIdComboGi = 1106,
  kIdComboShadows = 1107,
  kIdComboReflections = 1108,
  kIdComboDof = 1109,
  kIdComboBloom = 1110,
  kIdComboShading = 1111,
  kIdComboAniso = 1112,
  kIdComboLowLatency = 1113,
  kIdCheckVsync = 1120,
  kIdCheckVolfog = 1121,
  kIdCheckAddedPointlights = 1122,
  kIdCheckNeuralPbr = 1123,
  kIdBtnSave = 1201,
  kIdBtnPlay = 1202,
  kIdBtnUpdate = 1203,
  kIdBtnImportSave = 1204,
  kIdBtnReportBug = 1205,
  kIdBtnPatreon = 1206,
  kIdBtnKofi = 1207,
  kIdBtnCompileShaders = 1208,
  kIdBtnBakePbr = 1209,
  kIdBtnRevertVersion = 1210,
};

// Palette — Armored Core Industrial Dark Gunmetal
constexpr COLORREF kColorBg = RGB(0x14, 0x17, 0x1C);
constexpr COLORREF kColorCardBg = RGB(0x0F, 0x13, 0x1A);
constexpr COLORREF kColorCardBorder = RGB(0x3E, 0x4A, 0x5C);
constexpr COLORREF kColorEditBg = RGB(0x10, 0x14, 0x1B);
constexpr COLORREF kColorEditBorder = RGB(0x3A, 0x46, 0x58);
constexpr COLORREF kColorText = RGB(0xE6, 0xEC, 0xF2);
constexpr COLORREF kColorMuted = RGB(0x98, 0xA6, 0xB6);
constexpr COLORREF kColorAccent = RGB(0xE0, 0x8A, 0x2E);
constexpr COLORREF kColorAccentHover = RGB(0xF0, 0x9C, 0x3E);
constexpr COLORREF kColorAccentPressed = RGB(0xC6, 0x74, 0x1E);
constexpr COLORREF kColorAmberSubtleBg = RGB(0x2A, 0x20, 0x15);
constexpr COLORREF kColorAmberSubtleHover = RGB(0x38, 0x2A, 0x1B);
constexpr COLORREF kColorAmberSubtlePressed = RGB(0x20, 0x18, 0x10);
constexpr COLORREF kColorAmberText = RGB(0xF6, 0xBA, 0x6F);
constexpr COLORREF kColorCompiledBg = RGB(0x14, 0x27, 0x1E);
constexpr COLORREF kColorCompiledHover = RGB(0x1B, 0x34, 0x28);
constexpr COLORREF kColorCompiledPressed = RGB(0x10, 0x1F, 0x18);
constexpr COLORREF kColorCompiledGreen = RGB(0x38, 0xC1, 0x72);
constexpr COLORREF kColorCompiledText = RGB(0x9E, 0xE6, 0xBC);
constexpr COLORREF kColorSecondary = RGB(0x25, 0x2D, 0x38);
constexpr COLORREF kColorSecondaryHover = RGB(0x32, 0x3C, 0x4B);
constexpr COLORREF kColorSecondaryPressed = RGB(0x1C, 0x22, 0x2B);
constexpr COLORREF kColorSecondaryBorder = RGB(0x46, 0x53, 0x67);
constexpr COLORREF kColorDisabledBg = RGB(0x1E, 0x24, 0x2E);
constexpr COLORREF kColorDisabledBorder = RGB(0x2E, 0x36, 0x44);
constexpr COLORREF kColorDisabledText = RGB(0x62, 0x6E, 0x7E);
constexpr COLORREF kColorStatusReady = RGB(0x38, 0xC1, 0x72);
constexpr COLORREF kColorStatusWarn = RGB(0xE5, 0xA9, 0x3B);
constexpr COLORREF kColorStatusInvalid = RGB(0xE0, 0x52, 0x52);
constexpr COLORREF kColorUpdateAlert = RGB(0xFF, 0x4D, 0x4D);

struct GameTabMeta {
  GameTab tab;
  WORD control_id;
  const wchar_t* display_name;
  const wchar_t* fallback_label;
  const wchar_t* logo_filename;
  const wchar_t* window_title;
  const wchar_t* tooltip_enabled;
  const wchar_t* tooltip_disabled;
};

constexpr GameTabMeta kGameTabs[4] = {
    {
        GameTab::kAc4,
        kIdTabAc4,
        L"Armored Core 4",
        L"ARMORED CORE 4",
        L"ac4_logo.png",
        L"Armored Core 4 PC Remaster Launcher",
        L"Armored Core 4 — PC Remaster Launcher",
        L"Armored Core 4 — Coming Soon\nFuture recomp launcher page (currently unavailable).",
    },
    {
        GameTab::kAcfa,
        kIdTabAcfa,
        L"Armored Core: For Answer",
        L"ARMORED CORE: FOR ANSWER",
        L"acfa_logo.png",
        L"AC: For Answer PC Remaster Launcher",
        L"Armored Core: For Answer — PC Remaster Launcher",
        L"Armored Core: For Answer — Unavailable",
    },
    {
        GameTab::kAcv,
        kIdTabAcv,
        L"Armored Core V",
        L"ARMORED CORE V",
        L"acv_logo.png",
        L"Armored Core V PC Remaster Launcher",
        L"Armored Core V — PC Remaster Launcher",
        L"Armored Core V — Coming Soon\nFuture recomp launcher page (currently unavailable).",
    },
    {
        GameTab::kAcvd,
        kIdTabAcvd,
        L"Armored Core: Verdict Day",
        L"ARMORED CORE: VERDICT DAY",
        L"acvd_logo.png",
        L"Armored Core: Verdict Day PC Remaster Launcher",
        L"Armored Core: Verdict Day — PC Remaster Launcher",
        L"Armored Core: Verdict Day — Coming Soon\nFuture recomp launcher page (currently unavailable).",
    },
};

// Logical layout constants (all game-page coordinates offset by kPageTop)
constexpr int kBadgeX = 16;
constexpr int kBadgeY = kPageTop + 12;
constexpr int kBadgeW = 398;
constexpr int kBadgeH = 36;

constexpr int kCreditsX = 16;
constexpr int kCreditsY = kPageTop + 56;
constexpr int kCreditsW = 398;
constexpr int kCreditsH = 135;

constexpr int kFooterPillX = 16;
constexpr int kFooterPillY = kPageTop + 670;
constexpr int kFooterPillW = 398;
constexpr int kFooterPillH = 44;

constexpr int kRightColX = 426;
constexpr int kRightColW = 478;

constexpr int kSavePillX = kRightColX;
constexpr int kSavePillY = kFooterPillY;
constexpr int kSavePillW = kRightColW;
constexpr int kSavePillH = kFooterPillH;

constexpr int kCard1Y = kPageTop + 12;
constexpr int kCard1H = 136;

constexpr int kCard2Y = kPageTop + 156;
constexpr int kCard2H = 392;

constexpr int kShaderCardY = kPageTop + 556;
constexpr int kShaderCardH = 46;

constexpr int kActionRowY = kPageTop + 624;
constexpr int kActionRowH = 38;

constexpr int kUpdateBannerX = 420;
constexpr int kUpdateBannerY = kPageTop + 606;
constexpr int kUpdateBannerW = 130;
constexpr int kUpdateBannerH = 16;

constexpr int kGraphicsRowY0 = kPageTop + 184;
constexpr int kGraphicsRowStep = 25;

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

std::string WideToUtf8(const std::wstring& wide) {
  if (wide.empty()) {
    return {};
  }
  const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                         static_cast<int>(wide.size()), nullptr, 0, nullptr,
                                         nullptr);
  if (needed <= 0) {
    return {};
  }
  std::string out(static_cast<size_t>(needed), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed,
                      nullptr, nullptr);
  return out;
}

std::wstring GetControlText(HWND hwnd) {
  if (!hwnd) {
    return {};
  }
  const int len = GetWindowTextLengthW(hwnd);
  if (len <= 0) {
    return {};
  }
  std::wstring buf(static_cast<size_t>(len) + 1, L'\0');
  const int copied = GetWindowTextW(hwnd, buf.data(), len + 1);
  buf.resize(copied > 0 ? static_cast<size_t>(copied) : 0);
  return buf;
}

Gdiplus::Color ToGdipColor(COLORREF c, BYTE alpha = 255) {
  return Gdiplus::Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c));
}

void BuildRoundedRectPath(Gdiplus::GraphicsPath& path,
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

void BuildTopRoundedRectPath(Gdiplus::GraphicsPath& path,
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
  path.AddLine(x + w, y + d * 0.5f, x + w, y + h);
  path.AddLine(x + w, y + h, x, y + h);
  path.AddLine(x, y + h, x, y + d * 0.5f);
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
  BuildRoundedRectPath(path, x + 0.5f, y + 0.5f, w - 1.0f, h - 1.0f, radius);
  Gdiplus::SolidBrush brush(fill);
  g.FillPath(&brush, &path);
  if (border.GetA() > 0 && border_w > 0.0f) {
    Gdiplus::Pen pen(border, border_w);
    g.DrawPath(&pen, &path);
  }
}

void DrawFilledCircle(HDC hdc, int cx, int cy, int r, COLORREF color) {
  Gdiplus::Graphics g(hdc);
  g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
  Gdiplus::SolidBrush brush(ToGdipColor(color, 255));
  g.FillEllipse(&brush, cx - r, cy - r, r * 2, r * 2);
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

std::wstring FormatMegabytes(uint64_t bytes) {
  const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
  wchar_t buf[64]{};
  swprintf_s(buf, L"%.1f MB", mb);
  return buf;
}

void DrawGreenCheckmarkBadge(Gdiplus::Graphics& g,
                             Gdiplus::REAL x,
                             Gdiplus::REAL y,
                             Gdiplus::REAL size,
                             bool disabled) {
  const Gdiplus::Color ring_fill =
      disabled ? Gdiplus::Color(40, 0x62, 0x6E, 0x7E) : Gdiplus::Color(46, 0x38, 0xC1, 0x72);
  const Gdiplus::Color check_col =
      disabled ? ToGdipColor(kColorDisabledText, 255) : ToGdipColor(kColorCompiledGreen, 255);

  Gdiplus::SolidBrush bg(ring_fill);
  g.FillEllipse(&bg, x, y, size, size);

  Gdiplus::Pen ring_pen(disabled ? ToGdipColor(kColorDisabledBorder, 200)
                                 : Gdiplus::Color(170, 0x38, 0xC1, 0x72),
                        1.15f);
  g.DrawEllipse(&ring_pen, x + 0.5f, y + 0.5f, size - 1.0f, size - 1.0f);

  Gdiplus::Pen check_pen(check_col, (std::max)(1.8f, size * 0.145f));
  check_pen.SetStartCap(Gdiplus::LineCapRound);
  check_pen.SetEndCap(Gdiplus::LineCapRound);
  check_pen.SetLineJoin(Gdiplus::LineJoinRound);

  Gdiplus::PointF pts[3] = {
      {x + size * 0.25f, y + size * 0.52f},
      {x + size * 0.43f, y + size * 0.70f},
      {x + size * 0.76f, y + size * 0.33f},
  };
  g.DrawLines(&check_pen, pts, 3);
}

void DrawAmberSparkIcon(Gdiplus::Graphics& g,
                        Gdiplus::REAL x,
                        Gdiplus::REAL y,
                        Gdiplus::REAL size,
                        const Gdiplus::Color& color) {
  const Gdiplus::REAL cx = x + size * 0.5f;
  const Gdiplus::REAL cy = y + size * 0.5f;
  const Gdiplus::REAL r = size * 0.46f;
  const Gdiplus::REAL m = size * 0.16f;

  Gdiplus::GraphicsPath path;
  path.StartFigure();
  path.AddLine(cx, cy - r, cx + m, cy - m);
  path.AddLine(cx + m, cy - m, cx + r, cy);
  path.AddLine(cx + r, cy, cx + m, cy + m);
  path.AddLine(cx + m, cy + m, cx, cy + r);
  path.AddLine(cx, cy + r, cx - m, cy + m);
  path.AddLine(cx - m, cy + m, cx - r, cy);
  path.AddLine(cx - r, cy, cx - m, cy - m);
  path.CloseFigure();

  Gdiplus::SolidBrush brush(color);
  g.FillPath(&brush, &path);
}

void DrawPatreonLogo(Gdiplus::Graphics& g,
                     Gdiplus::REAL x,
                     Gdiplus::REAL y,
                     Gdiplus::REAL size,
                     const Gdiplus::Color& color) {
  const Gdiplus::REAL s = size / 24.0f;
  auto px = [x, s](Gdiplus::REAL v) { return x + v * s; };
  auto py = [y, s](Gdiplus::REAL v) { return y + v * s; };

  Gdiplus::GraphicsPath path;
  path.StartFigure();
  path.AddBezier(px(22.957f), py(7.210f), px(22.953f), py(4.146f), px(20.566f), py(1.634f),
                 px(17.766f), py(0.728f));
  path.AddBezier(px(17.766f), py(0.728f), px(14.288f), py(-0.397f), px(9.702f), py(-0.234f),
                 px(6.382f), py(1.332f));
  path.AddBezier(px(6.382f), py(1.332f), px(2.357f), py(3.231f), px(1.093f), py(7.391f),
                 px(1.046f), py(11.540f));
  path.AddBezier(px(1.046f), py(11.540f), px(1.007f), py(14.951f), px(1.348f), py(23.936f),
                 px(6.415f), py(24.000f));
  path.AddBezier(px(6.415f), py(24.000f), px(10.180f), py(24.047f), px(10.741f), py(19.196f),
                 px(12.483f), py(16.859f));
  path.AddBezier(px(12.483f), py(16.859f), px(13.723f), py(15.197f), px(15.319f), py(14.727f),
                 px(17.284f), py(14.241f));
  path.AddBezier(px(17.284f), py(14.241f), px(20.660f), py(13.405f), px(22.962f), py(10.740f),
                 px(22.957f), py(7.210f));
  path.CloseFigure();

  Gdiplus::SolidBrush brush(color);
  g.FillPath(&brush, &path);
}

void DrawKofiLogo(Gdiplus::Graphics& g,
                  Gdiplus::REAL x,
                  Gdiplus::REAL y,
                  Gdiplus::REAL w,
                  Gdiplus::REAL h,
                  const Gdiplus::Color& cup_color,
                  const Gdiplus::Color& heart_color) {
  constexpr Gdiplus::REAL kSrcMinX = 1.949f;
  constexpr Gdiplus::REAL kSrcMinY = 4.662f;
  constexpr Gdiplus::REAL kSrcW = 20.103f;
  constexpr Gdiplus::REAL kSrcH = 14.675f;
  const Gdiplus::REAL scale = std::min(w / kSrcW, h / kSrcH);
  const Gdiplus::REAL ox = x + (w - kSrcW * scale) * 0.5f - kSrcMinX * scale;
  const Gdiplus::REAL oy = y + (h - kSrcH * scale) * 0.5f - kSrcMinY * scale;
  auto px = [ox, scale](Gdiplus::REAL v) { return ox + v * scale; };
  auto py = [oy, scale](Gdiplus::REAL v) { return oy + v * scale; };

  Gdiplus::GraphicsPath cup_path(Gdiplus::FillModeAlternate);
  // Figure 1: mug + handle outer silhouette.
  cup_path.StartFigure();
  cup_path.AddBezier(px(11.351f), py(4.662f), px(15.559f), py(4.662f), px(16.441f), py(4.714f),
                     px(17.922f), py(4.844f));
  cup_path.AddBezier(px(17.922f), py(4.844f), px(20.546f), py(5.155f), px(22.052f), py(6.428f),
                     px(22.052f), py(8.844f));
  cup_path.AddLine(px(22.052f), py(8.844f), px(22.052f), py(9.234f));
  cup_path.AddBezier(px(22.052f), py(9.234f), px(22.052f), py(11.390f), px(20.260f), py(13.078f),
                     px(18.182f), py(13.078f));
  cup_path.AddLine(px(18.182f), py(13.078f), px(17.247f), py(13.078f));
  cup_path.AddLine(px(17.247f), py(13.078f), px(17.091f), py(13.727f));
  cup_path.AddBezier(px(17.091f), py(13.727f), px(16.883f), py(14.740f), px(16.494f), py(15.545f),
                     px(16.052f), py(16.273f));
  cup_path.AddBezier(px(16.052f), py(16.273f), px(15.143f), py(17.701f), px(13.507f), py(19.337f),
                     px(10.130f), py(19.337f));
  cup_path.AddLine(px(10.130f), py(19.337f), px(9.325f), py(19.337f));
  cup_path.AddBezier(px(9.325f), py(19.337f), px(6.754f), py(19.337f), px(4.494f), py(18.454f),
                     px(3.247f), py(16.142f));
  cup_path.AddBezier(px(3.247f), py(16.142f), px(2.157f), py(14.142f), px(1.949f), py(11.987f),
                     px(1.949f), py(8.636f));
  cup_path.AddBezier(px(1.949f), py(8.636f), px(1.949f), py(6.455f), px(2.806f), py(5.234f),
                     px(4.961f), py(4.922f));
  cup_path.AddBezier(px(4.961f), py(4.922f), px(6.494f), py(4.689f), px(8.520f), py(4.662f),
                     px(11.351f), py(4.662f));
  cup_path.CloseFigure();

  // Figure 2: handle cutout hole.
  cup_path.StartFigure();
  cup_path.AddBezier(px(17.898f), py(6.949f), px(17.482f), py(6.949f), px(17.248f), py(7.183f),
                     px(17.248f), py(7.495f));
  cup_path.AddLine(px(17.248f), py(7.495f), px(17.248f), py(10.430f));
  cup_path.AddBezier(px(17.248f), py(10.430f), px(17.248f), py(10.741f), px(17.482f), py(10.975f),
                     px(17.898f), py(10.975f));
  cup_path.AddBezier(px(17.898f), py(10.975f), px(19.222f), py(10.975f), px(19.949f), py(10.221f),
                     px(19.949f), py(8.975f));
  cup_path.AddBezier(px(19.949f), py(8.975f), px(19.949f), py(7.729f), px(19.222f), py(6.949f),
                     px(17.898f), py(6.949f));
  cup_path.CloseFigure();

  Gdiplus::SolidBrush cup_brush(cup_color);
  g.FillPath(&cup_brush, &cup_path);

  Gdiplus::GraphicsPath heart_path;
  heart_path.StartFigure();
  heart_path.AddBezier(px(7.507f), py(7.131f), px(5.689f), py(7.131f), px(4.494f), py(8.611f),
                       px(4.494f), py(10.273f));
  heart_path.AddBezier(px(4.494f), py(10.273f), px(4.494f), py(11.806f), px(5.352f), py(13.130f),
                       px(6.443f), py(14.170f));
  heart_path.AddBezier(px(6.443f), py(14.170f), px(7.170f), py(14.871f), px(8.313f), py(15.599f),
                       px(9.092f), py(16.066f));
  heart_path.AddBezier(px(9.092f), py(16.066f), px(9.556f), py(16.343f), px(10.135f), py(16.343f),
                       px(10.599f), py(16.066f));
  heart_path.AddBezier(px(10.599f), py(16.066f), px(11.379f), py(15.599f), px(12.521f), py(14.871f),
                       px(13.222f), py(14.170f));
  heart_path.AddBezier(px(13.222f), py(14.170f), px(14.339f), py(13.131f), px(15.196f), py(11.806f),
                       px(15.196f), py(10.273f));
  heart_path.AddBezier(px(15.196f), py(10.273f), px(15.196f), py(8.611f), px(13.949f), py(7.131f),
                       px(12.157f), py(7.131f));
  heart_path.AddBezier(px(12.157f), py(7.131f), px(11.092f), py(7.131f), px(10.365f), py(7.676f),
                       px(9.819f), py(8.429f));
  heart_path.AddBezier(px(9.819f), py(8.429f), px(9.326f), py(7.676f), px(8.573f), py(7.131f),
                       px(7.507f), py(7.131f));
  heart_path.CloseFigure();

  Gdiplus::SolidBrush heart_brush(heart_color);
  g.FillPath(&heart_brush, &heart_path);
}

void AddComboItem(HWND combo, const wchar_t* text) {
  SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text));
}

int GetComboSelection(HWND combo, int fallback) {
  const LRESULT sel = SendMessageW(combo, CB_GETCURSEL, 0, 0);
  return (sel == CB_ERR) ? fallback : static_cast<int>(sel);
}

void SetComboSelection(HWND combo, int index) {
  SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
}

void TrySetDarkTheme(HWND hwnd, const wchar_t* theme_name) {
  if (hwnd) {
    SetWindowTheme(hwnd, theme_name, nullptr);
  }
}

std::wstring FormatWin32Error(DWORD code) {
  wchar_t* buffer = nullptr;
  const DWORD flags =
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
  const DWORD len = FormatMessageW(flags, nullptr, code, 0, reinterpret_cast<LPWSTR>(&buffer), 0,
                                   nullptr);
  std::wstring msg = L"Error " + std::to_wstring(code);
  if (len > 0 && buffer != nullptr) {
    std::wstring text(buffer, len);
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ')) {
      text.pop_back();
    }
    if (!text.empty()) {
      msg += L": " + text;
    }
    LocalFree(buffer);
  }
  return msg;
}

}  // namespace

LauncherWindow::~LauncherWindow() {
  StopGameWaitThread();
  if (extractor_.IsRunning()) {
    extractor_.Cancel();
  }
  if (updater_.IsBusy()) {
    updater_.Cancel();
  }
  DestroyResources();
}

void LauncherWindow::StopGameWaitThread() {
  if (game_wait_cancel_event_) {
    SetEvent(game_wait_cancel_event_);
  }
  if (game_wait_thread_.joinable()) {
    game_wait_thread_.join();
  }
  if (game_wait_cancel_event_) {
    CloseHandle(game_wait_cancel_event_);
    game_wait_cancel_event_ = nullptr;
  }
}

void LauncherWindow::AddControlTooltip(HWND ctrl, const wchar_t* text) {
  if (!tooltip_hwnd_ || !ctrl || !text) {
    return;
  }
  TTTOOLINFOW ti{};
  ti.cbSize = sizeof(ti);
  ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
  ti.hwnd = hwnd_;
  ti.uId = reinterpret_cast<UINT_PTR>(ctrl);
  ti.lpszText = const_cast<LPWSTR>(text);
  SendMessageW(tooltip_hwnd_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
}

void LauncherWindow::UpdateControlTooltip(HWND ctrl, const wchar_t* text) {
  if (!tooltip_hwnd_ || !ctrl || !text) {
    return;
  }
  TTTOOLINFOW ti{};
  ti.cbSize = sizeof(ti);
  ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
  ti.hwnd = hwnd_;
  ti.uId = reinterpret_cast<UINT_PTR>(ctrl);
  ti.lpszText = const_cast<LPWSTR>(text);
  SendMessageW(tooltip_hwnd_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&ti));
}

void LauncherWindow::AddRectTooltip(UINT_PTR id, const RECT& rect, const wchar_t* text) {
  if (!tooltip_hwnd_ || !text) {
    return;
  }
  TTTOOLINFOW ti{};
  ti.cbSize = sizeof(ti);
  ti.uFlags = TTF_SUBCLASS;
  ti.hwnd = hwnd_;
  ti.uId = id;
  ti.rect = rect;
  ti.lpszText = const_cast<LPWSTR>(text);
  SendMessageW(tooltip_hwnd_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
}

int LauncherWindow::Scale(int logical_px) const {
  return MulDiv(logical_px, static_cast<int>(dpi_), 96);
}

RECT LauncherWindow::ScaleRect(int x, int y, int w, int h) const {
  RECT r{};
  r.left = Scale(x);
  r.top = Scale(y);
  r.right = Scale(x + w);
  r.bottom = Scale(y + h);
  return r;
}

void LauncherWindow::CreateFonts() {
  auto make_font = [this](int pt_height, int weight, const wchar_t* face) -> HFONT {
    const int pixel_height = -MulDiv(pt_height, static_cast<int>(dpi_), 72);
    return CreateFontW(pixel_height, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_SWISS, face);
  };

  font_title_ = make_font(12, FW_BOLD, L"Segoe UI Semibold");
  font_subtitle_ = make_font(8, FW_SEMIBOLD, L"Segoe UI Semibold");
  font_section_ = make_font(9, FW_BOLD, L"Segoe UI Semibold");
  font_body_ = make_font(8, FW_NORMAL, L"Segoe UI");
  font_body_bold_ = make_font(9, FW_SEMIBOLD, L"Segoe UI Semibold");
  font_small_ = make_font(8, FW_NORMAL, L"Segoe UI");
  font_button_ = make_font(9, FW_SEMIBOLD, L"Segoe UI Semibold");
  font_play_ = make_font(11, FW_BOLD, L"Segoe UI Semibold");
}

void LauncherWindow::LoadTabLogos() {
  for (size_t i = 0; i < kGameTabCount; ++i) {
    delete tab_logos_[i];
    tab_logos_[i] = nullptr;

    std::vector<std::filesystem::path> candidates;
    if (!paths_.launcher_dir.empty()) {
      candidates.push_back(paths_.launcher_dir / L"logos" / kGameTabs[i].logo_filename);
    }
    if (!paths_.repo_root.empty()) {
      candidates.push_back(paths_.repo_root / L"launcher" / L"assets" / L"logos" /
                           kGameTabs[i].logo_filename);
    }

    std::error_code ec;
    for (const auto& candidate : candidates) {
      if (std::filesystem::is_regular_file(candidate, ec)) {
        auto img =
            std::unique_ptr<Gdiplus::Bitmap>(Gdiplus::Bitmap::FromFile(candidate.c_str(), FALSE));
        if (img && img->GetLastStatus() == Gdiplus::Ok && img->GetWidth() > 0 &&
            img->GetHeight() > 0) {
          tab_logos_[i] = img.release();
          break;
        }
      }
      ec.clear();
    }
  }
}

void LauncherWindow::CreateCompositedBackground() {
  if (composited_bg_dc_) {
    if (composited_bg_old_bmp_) {
      SelectObject(composited_bg_dc_, composited_bg_old_bmp_);
      composited_bg_old_bmp_ = nullptr;
    }
    DeleteDC(composited_bg_dc_);
    composited_bg_dc_ = nullptr;
  }
  if (composited_bg_bmp_) {
    DeleteObject(composited_bg_bmp_);
    composited_bg_bmp_ = nullptr;
  }

  const int w = Scale(kClientLogicalW);
  const int h = Scale(kClientLogicalH);
  const int page_top = Scale(kPageTop);
  const int page_h = h - page_top;

  HDC screen_dc = GetDC(hwnd_);
  composited_bg_dc_ = CreateCompatibleDC(screen_dc);
  composited_bg_bmp_ = CreateCompatibleBitmap(screen_dc, w, h);
  composited_bg_old_bmp_ = SelectObject(composited_bg_dc_, composited_bg_bmp_);
  ReleaseDC(hwnd_, screen_dc);

  Gdiplus::Graphics g(composited_bg_dc_);
  g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
  g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
  g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
  g.SetCompositingQuality(Gdiplus::CompositingQualityHighQuality);

  // --- Top Game-Selector Tab Bar Strip ---
  {
    Gdiplus::LinearGradientBrush tab_strip_bg(
        Gdiplus::Point(0, 0), Gdiplus::Point(0, page_top),
        Gdiplus::Color(255, 11, 14, 19), Gdiplus::Color(255, 15, 19, 26));
    g.FillRectangle(&tab_strip_bg, 0, 0, w, page_top);

    Gdiplus::Pen strip_div(Gdiplus::Color(185, 62, 74, 92), 1.0f);
    g.DrawLine(&strip_div, 0.0f, static_cast<Gdiplus::REAL>(page_top - 1),
               static_cast<Gdiplus::REAL>(w), static_cast<Gdiplus::REAL>(page_top - 1));
  }

  // Clip wallpaper & page artwork strictly below the top tab bar.
  g.SetClip(Gdiplus::Rect(0, page_top, w, page_h));

  // Locate per-game background artwork next to the executable, falling back to repo assets.
  std::vector<std::filesystem::path> candidates;
  if (IsAcvdActive()) {
    if (!paths_.launcher_dir.empty()) {
      candidates.push_back(paths_.launcher_dir / "acvd_bg.jpg");
      candidates.push_back(paths_.launcher_dir / "acvd_bg.png");
    }
    if (!acfa_paths_.repo_root.empty()) {
      candidates.push_back(acfa_paths_.repo_root / "launcher" / "assets" / "acvd_bg.jpg");
      candidates.push_back(acfa_paths_.repo_root / "launcher" / "assets" / "acvd_bg.png");
    }
    if (!acvd_paths_.repo_root.empty()) {
      candidates.push_back(acvd_paths_.repo_root / "launcher" / "assets" / "acvd_bg.jpg");
      candidates.push_back(acvd_paths_.repo_root / "launcher" / "assets" / "acvd_bg.png");
    }
  } else {
    if (!paths_.launcher_dir.empty()) {
      candidates.push_back(paths_.launcher_dir / "launcher_bg.jpg");
    }
    if (!acfa_paths_.repo_root.empty()) {
      candidates.push_back(acfa_paths_.repo_root / "launcher" / "assets" / "launcher_bg.jpg");
    }
  }

  std::unique_ptr<Gdiplus::Bitmap> bg_image;
  std::error_code ec;
  for (const auto& candidate : candidates) {
    if (std::filesystem::is_regular_file(candidate, ec)) {
      auto img = std::unique_ptr<Gdiplus::Bitmap>(Gdiplus::Bitmap::FromFile(candidate.c_str(), FALSE));
      if (img && img->GetLastStatus() == Gdiplus::Ok && img->GetWidth() > 0 && img->GetHeight() > 0) {
        bg_image = std::move(img);
        break;
      }
    }
    ec.clear();
  }

  if (bg_image) {
    // Aspect-preserving centered cover fit inside the game page canvas.
    const double dst_w = static_cast<double>(w);
    const double dst_h = static_cast<double>(page_h);
    const double img_w = static_cast<double>(bg_image->GetWidth());
    const double img_h = static_cast<double>(bg_image->GetHeight());
    const double scale = std::max(dst_w / img_w, dst_h / img_h);
    const double src_w = dst_w / scale;
    const double src_h = dst_h / scale;
    const double src_x = (img_w - src_w) * 0.5;
    const double src_y = (img_h - src_h) * 0.5;

    g.DrawImage(bg_image.get(),
                Gdiplus::RectF(0.0f, static_cast<Gdiplus::REAL>(page_top),
                               static_cast<Gdiplus::REAL>(w), static_cast<Gdiplus::REAL>(page_h)),
                static_cast<Gdiplus::REAL>(src_x), static_cast<Gdiplus::REAL>(src_y),
                static_cast<Gdiplus::REAL>(src_w), static_cast<Gdiplus::REAL>(src_h),
                Gdiplus::UnitPixel);
  } else {
    // Crisp dark tactical HUD procedural backdrop when no custom launcher_bg.jpg is present.
    Gdiplus::LinearGradientBrush base_grad(
        Gdiplus::Point(0, page_top), Gdiplus::Point(w, h),
        Gdiplus::Color(255, 22, 27, 35), Gdiplus::Color(255, 10, 13, 18));
    g.FillRectangle(&base_grad, 0, page_top, w, page_h);

    // Subtle soft warm amber directional accent glow behind the left telemetry region.
    {
      Gdiplus::GraphicsPath glow_path;
      const Gdiplus::REAL gx = static_cast<Gdiplus::REAL>(Scale(-120));
      const Gdiplus::REAL gy = static_cast<Gdiplus::REAL>(Scale(kPageTop + 160));
      const Gdiplus::REAL gw = static_cast<Gdiplus::REAL>(Scale(680));
      const Gdiplus::REAL gh = static_cast<Gdiplus::REAL>(Scale(620));
      glow_path.AddEllipse(gx, gy, gw, gh);
      Gdiplus::PathGradientBrush pgb(&glow_path);
      pgb.SetCenterColor(Gdiplus::Color(34, 224, 138, 46));
      Gdiplus::Color edge_colors[1] = {Gdiplus::Color(0, 224, 138, 46)};
      int count = 1;
      pgb.SetSurroundColors(edge_colors, &count);
      g.FillPath(&pgb, &glow_path);
    }

    // Subtle coordinate grid (32px logical spacing).
    {
      const int step = Scale(32);
      Gdiplus::Pen grid_pen(Gdiplus::Color(16, 130, 152, 184), 1.0f);
      for (int x = step; x < w; x += step) {
        g.DrawLine(&grid_pen, x, page_top, x, h);
      }
      for (int y = page_top + step; y < h; y += step) {
        g.DrawLine(&grid_pen, 0, y, w, y);
      }
      Gdiplus::Pen major_pen(Gdiplus::Color(26, 160, 184, 214), 1.0f);
      for (int x = step * 4; x < w; x += step * 4) {
        g.DrawLine(&major_pen, x, page_top, x, h);
      }
      for (int y = page_top + step * 4; y < h; y += step * 4) {
        g.DrawLine(&major_pen, 0, y, w, y);
      }
    }

    // Tactical HUD framing geometry: concentric telemetry rings & reticle ticks in lower-left open area.
    {
      const Gdiplus::REAL cx = static_cast<Gdiplus::REAL>(Scale(210));
      const Gdiplus::REAL cy = static_cast<Gdiplus::REAL>(Scale(kPageTop + 368));
      Gdiplus::Pen ring_outer(Gdiplus::Color(36, 224, 138, 46), 1.25f);
      Gdiplus::Pen ring_mid(Gdiplus::Color(28, 128, 150, 182), 1.0f);
      Gdiplus::Pen ring_inner(Gdiplus::Color(22, 224, 138, 46), 1.0f);

      const Gdiplus::REAL r1 = static_cast<Gdiplus::REAL>(Scale(136));
      const Gdiplus::REAL r2 = static_cast<Gdiplus::REAL>(Scale(98));
      const Gdiplus::REAL r3 = static_cast<Gdiplus::REAL>(Scale(58));
      g.DrawArc(&ring_outer, cx - r1, cy - r1, r1 * 2.0f, r1 * 2.0f, 195.0f, 110.0f);
      g.DrawArc(&ring_outer, cx - r1, cy - r1, r1 * 2.0f, r1 * 2.0f, 20.0f, 95.0f);
      g.DrawEllipse(&ring_mid, cx - r2, cy - r2, r2 * 2.0f, r2 * 2.0f);
      g.DrawArc(&ring_inner, cx - r3, cy - r3, r3 * 2.0f, r3 * 2.0f, 125.0f, 250.0f);

      // Subtle crosshair ticks.
      const Gdiplus::REAL tick_gap = static_cast<Gdiplus::REAL>(Scale(16));
      const Gdiplus::REAL tick_len = static_cast<Gdiplus::REAL>(Scale(162));
      Gdiplus::Pen tick_pen(Gdiplus::Color(28, 148, 170, 202), 1.0f);
      g.DrawLine(&tick_pen, cx - tick_len, cy, cx - tick_gap, cy);
      g.DrawLine(&tick_pen, cx + tick_gap, cy, cx + tick_len, cy);
      g.DrawLine(&tick_pen, cx, cy - tick_len, cx, cy - tick_gap);
      g.DrawLine(&tick_pen, cx, cy + tick_gap, cx, cy + tick_len);

      // Diagonal accent lines framing the lower-left HUD zone.
      Gdiplus::Pen diag_pen(Gdiplus::Color(22, 224, 138, 46), 1.0f);
      g.DrawLine(&diag_pen, static_cast<Gdiplus::REAL>(Scale(16)),
                 static_cast<Gdiplus::REAL>(Scale(kPageTop + 492)),
                 static_cast<Gdiplus::REAL>(Scale(92)),
                 static_cast<Gdiplus::REAL>(Scale(kPageTop + 416)));
      g.DrawLine(&diag_pen, static_cast<Gdiplus::REAL>(Scale(312)),
                 static_cast<Gdiplus::REAL>(Scale(kPageTop + 258)),
                 static_cast<Gdiplus::REAL>(Scale(388)),
                 static_cast<Gdiplus::REAL>(Scale(kPageTop + 182)));

      // Crisp corner brackets in the bottom-right open area.
      Gdiplus::Pen bracket_pen(Gdiplus::Color(42, 224, 138, 46), 1.5f);
      const Gdiplus::REAL bx1 = static_cast<Gdiplus::REAL>(Scale(876));
      const Gdiplus::REAL by1 = static_cast<Gdiplus::REAL>(Scale(kPageTop + 556));
      const Gdiplus::REAL bl = static_cast<Gdiplus::REAL>(Scale(18));
      g.DrawLine(&bracket_pen, bx1, by1, bx1 - bl, by1);
      g.DrawLine(&bracket_pen, bx1, by1, bx1, by1 - bl);
    }

    // Subtle scanline texture band across the top edge of the page for mechanical polish.
    {
      Gdiplus::LinearGradientBrush top_accent(
          Gdiplus::Point(0, page_top), Gdiplus::Point(w, page_top),
          Gdiplus::Color(110, 224, 138, 46), Gdiplus::Color(0, 224, 138, 46));
      g.FillRectangle(&top_accent, 0, page_top, w, Scale(2));
    }
  }

  if (active_tab_ != GameTab::kAcfa && active_tab_ != GameTab::kAcvd) {
    g.ResetClip();
    return;
  }

  // Soft subtle scrim ONLY behind the right control area (y <= kPageTop + 548),
  // keeping the left visual area and bottom-right corner clean and balanced.
  const Gdiplus::REAL scrim_x = static_cast<Gdiplus::REAL>(Scale(390));
  const Gdiplus::REAL scrim_w = static_cast<Gdiplus::REAL>(w) - scrim_x;
  const Gdiplus::REAL scrim_h = static_cast<Gdiplus::REAL>(Scale(548));
  Gdiplus::LinearGradientBrush right_scrim(
      Gdiplus::PointF(scrim_x, static_cast<Gdiplus::REAL>(page_top)),
      Gdiplus::PointF(static_cast<Gdiplus::REAL>(w), static_cast<Gdiplus::REAL>(page_top)),
      Gdiplus::Color(0, 8, 11, 16), Gdiplus::Color(92, 8, 11, 16));
  g.FillRectangle(&right_scrim, scrim_x, static_cast<Gdiplus::REAL>(page_top), scrim_w, scrim_h);

  // --- Top-Left Minimal Header Badge ---
  FillAndStrokeRoundRect(g, static_cast<Gdiplus::REAL>(Scale(kBadgeX)),
                         static_cast<Gdiplus::REAL>(Scale(kBadgeY)),
                         static_cast<Gdiplus::REAL>(Scale(kBadgeW)),
                         static_cast<Gdiplus::REAL>(Scale(kBadgeH)),
                         static_cast<Gdiplus::REAL>(Scale(7)),
                         Gdiplus::Color(186, 14, 18, 24),
                         Gdiplus::Color(110, 224, 138, 46), 1.0f);
  // Thin 3px amber bar on left edge of badge.
  {
    Gdiplus::GraphicsPath accent_path;
    BuildRoundedRectPath(accent_path, static_cast<Gdiplus::REAL>(Scale(kBadgeX) + 1),
                         static_cast<Gdiplus::REAL>(Scale(kBadgeY) + 5),
                         static_cast<Gdiplus::REAL>(Scale(3)),
                         static_cast<Gdiplus::REAL>(Scale(kBadgeH) - 10),
                         static_cast<Gdiplus::REAL>(Scale(1)));
    Gdiplus::SolidBrush amber_brush(ToGdipColor(kColorAccent, 245));
    g.FillPath(&amber_brush, &accent_path);
  }

  // --- Compact Credits Card (upper-left panel) ---
  FillAndStrokeRoundRect(g, static_cast<Gdiplus::REAL>(Scale(kCreditsX)),
                         static_cast<Gdiplus::REAL>(Scale(kCreditsY)),
                         static_cast<Gdiplus::REAL>(Scale(kCreditsW)),
                         static_cast<Gdiplus::REAL>(Scale(kCreditsH)),
                         static_cast<Gdiplus::REAL>(Scale(8)),
                         Gdiplus::Color(182, 14, 18, 24),
                         Gdiplus::Color(105, 62, 74, 92), 1.0f);

  // --- Bottom-Left Compact Engine / Config Pill ---
  FillAndStrokeRoundRect(g, static_cast<Gdiplus::REAL>(Scale(kFooterPillX)),
                         static_cast<Gdiplus::REAL>(Scale(kFooterPillY)),
                         static_cast<Gdiplus::REAL>(Scale(kFooterPillW)),
                         static_cast<Gdiplus::REAL>(Scale(kFooterPillH)),
                         static_cast<Gdiplus::REAL>(Scale(8)),
                         Gdiplus::Color(188, 14, 18, 24),
                         Gdiplus::Color(100, 62, 74, 92), 1.0f);

  // --- Bottom-Right Compact Save Data Pill ---
  FillAndStrokeRoundRect(g, static_cast<Gdiplus::REAL>(Scale(kSavePillX)),
                         static_cast<Gdiplus::REAL>(Scale(kSavePillY)),
                         static_cast<Gdiplus::REAL>(Scale(kSavePillW)),
                         static_cast<Gdiplus::REAL>(Scale(kSavePillH)),
                         static_cast<Gdiplus::REAL>(Scale(8)),
                         Gdiplus::Color(188, 14, 18, 24),
                         Gdiplus::Color(100, 62, 74, 92), 1.0f);

  // --- Card 1: GAME FILES ---
  FillAndStrokeRoundRect(g, static_cast<Gdiplus::REAL>(Scale(kRightColX)),
                         static_cast<Gdiplus::REAL>(Scale(kCard1Y)),
                         static_cast<Gdiplus::REAL>(Scale(kRightColW)),
                         static_cast<Gdiplus::REAL>(Scale(kCard1H)),
                         static_cast<Gdiplus::REAL>(Scale(10)),
                         Gdiplus::Color(218, 15, 19, 26),
                         Gdiplus::Color(165, 62, 74, 92), 1.0f);

  // Edit box frame inside Card 1.
  FillAndStrokeRoundRect(g, static_cast<Gdiplus::REAL>(Scale(442)),
                         static_cast<Gdiplus::REAL>(Scale(kCard1Y + 63)),
                         static_cast<Gdiplus::REAL>(Scale(446)),
                         static_cast<Gdiplus::REAL>(Scale(26)),
                         static_cast<Gdiplus::REAL>(Scale(6)),
                         ToGdipColor(kColorEditBg, 245),
                         ToGdipColor(kColorEditBorder, 210), 1.0f);

  // --- Card 2: GRAPHICS & DISPLAY ---
  FillAndStrokeRoundRect(g, static_cast<Gdiplus::REAL>(Scale(kRightColX)),
                         static_cast<Gdiplus::REAL>(Scale(kCard2Y)),
                         static_cast<Gdiplus::REAL>(Scale(kRightColW)),
                         static_cast<Gdiplus::REAL>(Scale(kCard2H)),
                         static_cast<Gdiplus::REAL>(Scale(10)),
                         Gdiplus::Color(218, 15, 19, 26),
                         Gdiplus::Color(165, 62, 74, 92), 1.0f);

  // --- Card 3: SHADER CACHE ---
  FillAndStrokeRoundRect(g, static_cast<Gdiplus::REAL>(Scale(kRightColX)),
                         static_cast<Gdiplus::REAL>(Scale(kShaderCardY)),
                         static_cast<Gdiplus::REAL>(Scale(kRightColW)),
                         static_cast<Gdiplus::REAL>(Scale(kShaderCardH)),
                         static_cast<Gdiplus::REAL>(Scale(10)),
                         Gdiplus::Color(218, 15, 19, 26),
                         Gdiplus::Color(165, 62, 74, 92), 1.0f);

  // Subtle horizontal divider above checkboxes.
  {
    Gdiplus::Pen div_pen(Gdiplus::Color(135, 62, 74, 92), 1.0f);
    g.DrawLine(&div_pen, static_cast<Gdiplus::REAL>(Scale(442)),
               static_cast<Gdiplus::REAL>(Scale(kCard2Y + 358)),
               static_cast<Gdiplus::REAL>(Scale(888)),
               static_cast<Gdiplus::REAL>(Scale(kCard2Y + 358)));
  }

  g.ResetClip();

  // Static crisp GDI text painted onto the cached background.
  SetBkMode(composited_bg_dc_, TRANSPARENT);

  // Badge label
  SelectObject(composited_bg_dc_, font_section_);
  SetTextColor(composited_bg_dc_, kColorText);
  RECT badge_rc = ScaleRect(kBadgeX + 12, kBadgeY, kBadgeW - 76, kBadgeH);
  const wchar_t* badge_title = IsAcvdActive() ? L"AC: VERDICT DAY PC REMASTER LAUNCHER"
                                              : L"AC: FOR ANSWER PC REMASTER LAUNCHER";
  DrawTextW(composited_bg_dc_, badge_title, -1, &badge_rc,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

  // Version tag right-aligned inside badge
  SelectObject(composited_bg_dc_, font_small_);
  SetTextColor(composited_bg_dc_, kColorAccent);
  const std::wstring ver_label = L"v" + Utf8ToWide(GetCurrentLauncherVersionString());
  RECT ver_rc = ScaleRect(kBadgeX + 12, kBadgeY, kBadgeW - 24, kBadgeH);
  DrawTextW(composited_bg_dc_, ver_label.c_str(), -1, &ver_rc,
            DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

  // Credits card header & rows
  SelectObject(composited_bg_dc_, font_section_);
  SetTextColor(composited_bg_dc_, kColorAccent);
  RECT cr_hdr = ScaleRect(28, kCreditsY + 8, 374, 16);
  DrawTextW(composited_bg_dc_, L"CREDITS & FRAMEWORKS", -1, &cr_hdr,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

  struct CreditEntry {
    const wchar_t* name;
    const wchar_t* desc;
  };
  const CreditEntry kCredits[] = {
      {L"ReXGlue SDK v0.15.0", L" \u2014 Tom Clay (Xbox 360 Recompiler & Runtime)"},
      {L"Xenia Project", L" \u2014 Ben Vanik & Contributors (Xenos GPU & VFS)"},
      {L"SDL3 \u2022 Dear ImGui \u2022 FFmpeg", L" \u2014 Input, Overlay & Media"},
      {L"SMAA (iryoku / J. Jimenez)", L" \u2014 Subpixel Morphological AA"},
      {L"Streamline \u2022 FidelityFX \u2022 XeSS",
       L" \u2014 DLSS, FSR, XeSS, Reflex, Anti-Lag 2, XeLL"},
      {L"DirectX 12 \u2022 LLVM/Clang", L" \u2014 D3D12 Backend & Toolchain"},
  };
  SelectObject(composited_bg_dc_, font_small_);
  for (int i = 0; i < 6; ++i) {
    RECT row_rc = ScaleRect(28, kCreditsY + 28 + (i * 17), 374, 16);
    RECT measure_rc = row_rc;
    DrawTextW(composited_bg_dc_, kCredits[i].name, -1, &measure_rc,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_CALCRECT);

    SetTextColor(composited_bg_dc_, kColorText);
    DrawTextW(composited_bg_dc_, kCredits[i].name, -1, &row_rc,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    RECT desc_rc{measure_rc.right, row_rc.top, row_rc.right, row_rc.bottom};
    if (desc_rc.left < desc_rc.right) {
      SetTextColor(composited_bg_dc_, kColorMuted);
      DrawTextW(composited_bg_dc_, kCredits[i].desc, -1, &desc_rc,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
  }

  // Card 1 section header
  SelectObject(composited_bg_dc_, font_section_);
  SetTextColor(composited_bg_dc_, kColorAccent);
  RECT c1_hdr = ScaleRect(442, kCard1Y + 8, 240, 16);
  DrawTextW(composited_bg_dc_, L"GAME FILES", -1, &c1_hdr,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

  // Card 2 section header
  RECT c2_hdr = ScaleRect(442, kCard2Y + 8, 260, 16);
  DrawTextW(composited_bg_dc_, L"GRAPHICS & DISPLAY", -1, &c2_hdr,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

  // Card 2 row labels
  const wchar_t* row_labels[] = {
      L"Internal Resolution",
      L"Upscaling",
      L"Upscaling Mode",
      L"Anti-Aliasing",
      L"Ambient Occlusion",
      L"Global Illumination",
      L"Shadows",
      L"Reflections",
      L"Depth of Field",
      L"Bloom",
      L"Shading Model",
      L"Anisotropic Filtering",
      L"Low Latency (Reflex/Anti-Lag/XeLL)",
  };
  SelectObject(composited_bg_dc_, font_body_);
  SetTextColor(composited_bg_dc_, kColorText);
  for (int i = 0; i < 13; ++i) {
    RECT lbl_rc = ScaleRect(442, kGraphicsRowY0 + (kGraphicsRowStep * i), 188, 22);
    DrawTextW(composited_bg_dc_, row_labels[i], -1, &lbl_rc,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  }
}

void LauncherWindow::DestroyResources() {
  for (auto*& logo : tab_logos_) {
    delete logo;
    logo = nullptr;
  }

  if (composited_bg_dc_) {
    if (composited_bg_old_bmp_) {
      SelectObject(composited_bg_dc_, composited_bg_old_bmp_);
      composited_bg_old_bmp_ = nullptr;
    }
    DeleteDC(composited_bg_dc_);
    composited_bg_dc_ = nullptr;
  }
  if (composited_bg_bmp_) {
    DeleteObject(composited_bg_bmp_);
    composited_bg_bmp_ = nullptr;
  }

  auto del_obj = [](auto& obj) {
    if (obj) {
      DeleteObject(obj);
      obj = nullptr;
    }
  };
  del_obj(bg_brush_);
  del_obj(card_brush_);
  del_obj(edit_brush_);
  del_obj(card_border_pen_);
  del_obj(edit_border_pen_);

  del_obj(font_title_);
  del_obj(font_subtitle_);
  del_obj(font_section_);
  del_obj(font_body_);
  del_obj(font_body_bold_);
  del_obj(font_small_);
  del_obj(font_button_);
  del_obj(font_play_);
}

void LauncherWindow::EnableDarkTitleBar() {
  BOOL dark = TRUE;
  if (FAILED(DwmSetWindowAttribute(hwnd_, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark)))) {
    DwmSetWindowAttribute(hwnd_, kDwmwaUseImmersiveDarkModeFallback, &dark, sizeof(dark));
  }
}

bool LauncherWindow::Create(HINSTANCE instance) {
  instance_ = instance;

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = &LauncherWindow::WindowProc;
  wc.hInstance = instance_;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
  wc.hbrBackground = nullptr;
  wc.lpszClassName = kWindowClassName;
  RegisterClassExW(&wc);

  HDC screen_dc = GetDC(nullptr);
  if (screen_dc) {
    dpi_ = static_cast<UINT>(GetDeviceCaps(screen_dc, LOGPIXELSY));
    ReleaseDC(nullptr, screen_dc);
  }
  if (dpi_ == 0) {
    dpi_ = 96;
  }

  constexpr DWORD kStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
  RECT desired{0, 0, Scale(kClientLogicalW), Scale(kClientLogicalH)};
  AdjustWindowRectExForDpi(&desired, kStyle, FALSE, 0, dpi_);
  const int win_w = desired.right - desired.left;
  const int win_h = desired.bottom - desired.top;

  RECT work_area{};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &work_area, 0);
  const int pos_x = work_area.left + ((work_area.right - work_area.left) - win_w) / 2;
  const int pos_y = work_area.top + ((work_area.bottom - work_area.top) - win_h) / 2;

  hwnd_ = CreateWindowExW(0, kWindowClassName, kWindowTitle, kStyle, pos_x, pos_y, win_w, win_h,
                          nullptr, nullptr, instance_, this);
  return hwnd_ != nullptr;
}

void LauncherWindow::Show(int cmd_show) {
  if (!hwnd_) {
    return;
  }
  ShowWindow(hwnd_, cmd_show);
  UpdateWindow(hwnd_);
}

LRESULT CALLBACK LauncherWindow::WindowProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
  LauncherWindow* self = nullptr;
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
    self = static_cast<LauncherWindow*>(cs->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    self->hwnd_ = hwnd;
  } else {
    self = reinterpret_cast<LauncherWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  }
  if (self) {
    return self->HandleMessage(msg, wparam, lparam);
  }
  return DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT CALLBACK LauncherWindow::ButtonSubclassProc(HWND hwnd,
                                                    UINT msg,
                                                    WPARAM wparam,
                                                    LPARAM lparam,
                                                    UINT_PTR subclass_id,
                                                    DWORD_PTR ref_data) {
  auto* self = reinterpret_cast<LauncherWindow*>(ref_data);
  if (self) {
    switch (msg) {
      case WM_MOUSEMOVE:
        if (self->hovered_button_ != hwnd) {
          HWND prev = self->hovered_button_;
          self->hovered_button_ = hwnd;
          if (prev) {
            InvalidateRect(prev, nullptr, FALSE);
          }
          TRACKMOUSEEVENT tme{};
          tme.cbSize = sizeof(tme);
          tme.dwFlags = TME_LEAVE;
          tme.hwndTrack = hwnd;
          TrackMouseEvent(&tme);
          InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
      case WM_MOUSELEAVE:
        if (self->hovered_button_ == hwnd) {
          self->hovered_button_ = nullptr;
          InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
      case WM_NCDESTROY:
        RemoveWindowSubclass(hwnd, &LauncherWindow::ButtonSubclassProc, subclass_id);
        break;
      default:
        break;
    }
  }
  return DefSubclassProc(hwnd, msg, wparam, lparam);
}

bool LauncherWindow::IsLowLatencyItemEnabled(int item_idx) const {
  if (item_idx <= 0) {
    return true;  // Off is always selectable.
  }
  if (IsAcvdActive() && (item_idx == 3 || item_idx == 4)) {
    return false;  // AC:VD currently supports NVIDIA Reflex only (no Anti-Lag 2 / XeLL).
  }
  if (!gpu_info_.valid) {
    return true;  // If GPU probing failed, allow all supported options.
  }
  switch (item_idx) {
    case 1:  // NVIDIA Reflex
    case 2:  // NVIDIA Reflex + Boost
      return gpu_info_.IsNvidia();
    case 3:  // AMD Anti-Lag 2
      return gpu_info_.IsAmd();
    case 4:  // Intel XeLL
      return gpu_info_.IsIntel();
    default:
      return false;
  }
}

LRESULT CALLBACK LauncherWindow::LowLatencyListSubclassProc(HWND hwnd,
                                                            UINT msg,
                                                            WPARAM wparam,
                                                            LPARAM lparam,
                                                            UINT_PTR subclass_id,
                                                            DWORD_PTR ref_data) {
  auto* self = reinterpret_cast<LauncherWindow*>(ref_data);
  if (self && (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_LBUTTONDBLCLK)) {
    const LRESULT hit = SendMessageW(hwnd, LB_ITEMFROMPOINT, 0, lparam);
    if (HIWORD(hit) == 0) {
      const int idx = static_cast<int>(LOWORD(hit));
      if (!self->IsLowLatencyItemEnabled(idx)) {
        return 0;  // Block clicking grayed-out vendor options.
      }
    }
  }
  if (msg == WM_NCDESTROY) {
    RemoveWindowSubclass(hwnd, &LauncherWindow::LowLatencyListSubclassProc, subclass_id);
  }
  return DefSubclassProc(hwnd, msg, wparam, lparam);
}

LRESULT LauncherWindow::HandleMessage(UINT msg, WPARAM wparam, LPARAM lparam) {
  switch (msg) {
    case WM_CREATE:
      OnCreate();
      return 0;

    case WM_DESTROY:
      OnDestroy();
      PostQuitMessage(0);
      return 0;

    case WM_ERASEBKGND:
      return 1;

    case WM_PAINT:
      OnPaint();
      return 0;

    case WM_DRAWITEM:
      OnDrawItem(reinterpret_cast<const DRAWITEMSTRUCT*>(lparam));
      return TRUE;

    case WM_COMMAND:
      OnCommand(LOWORD(wparam), HIWORD(wparam));
      return 0;

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
      return reinterpret_cast<LRESULT>(
          OnCtlColor(reinterpret_cast<HDC>(wparam), reinterpret_cast<HWND>(lparam), msg));

    case kMsgExtractProgress: {
      std::unique_ptr<std::string> line(reinterpret_cast<std::string*>(lparam));
      if (line) {
        OnExtractProgress(*line);
      }
      return 0;
    }

    case kMsgExtractComplete: {
      std::unique_ptr<ExtractResult> result(reinterpret_cast<ExtractResult*>(lparam));
      if (result) {
        OnExtractComplete(*result);
      }
      return 0;
    }

    case kMsgUpdateCheckComplete: {
      std::unique_ptr<UpdateCheckResult> result(reinterpret_cast<UpdateCheckResult*>(lparam));
      if (result) {
        OnUpdateCheckComplete(*result);
      }
      return 0;
    }

    case kMsgReleaseListComplete: {
      std::unique_ptr<ReleaseListResult> result(reinterpret_cast<ReleaseListResult*>(lparam));
      if (result) {
        OnReleaseListComplete(*result);
      }
      return 0;
    }

    case kMsgUpdateProgress: {
      std::unique_ptr<DownloadProgress> progress(reinterpret_cast<DownloadProgress*>(lparam));
      if (progress) {
        OnUpdateProgress(*progress);
      }
      return 0;
    }

    case kMsgUpdatePrepareComplete: {
      std::unique_ptr<UpdatePrepareResult> result(reinterpret_cast<UpdatePrepareResult*>(lparam));
      if (result) {
        OnUpdatePrepareComplete(*result);
      }
      return 0;
    }

    case kMsgGameExited: {
      OnGameExited(static_cast<DWORD>(wparam));
      return 0;
    }

    default:
      break;
  }
  return DefWindowProcW(hwnd_, msg, wparam, lparam);
}

void LauncherWindow::OnCreate() {
  const UINT win_dpi = GetDpiForWindow(hwnd_);
  if (win_dpi > 0) {
    dpi_ = win_dpi;
  }

  bg_brush_ = CreateSolidBrush(kColorBg);
  card_brush_ = CreateSolidBrush(kColorCardBg);
  edit_brush_ = CreateSolidBrush(kColorEditBg);
  card_border_pen_ = CreatePen(PS_SOLID, 1, kColorCardBorder);
  edit_border_pen_ = CreatePen(PS_SOLID, 1, kColorEditBorder);

  CreateFonts();
  EnableDarkTitleBar();

  // Discover workspace/install paths and load saved configs for AC:FA and AC:VD.
  acfa_paths_ = DiscoverPathsForGame(GameId::kAcfa);
  acvd_paths_ = DiscoverPathsForGame(GameId::kAcvd);
  gpu_info_ = ProbePrimaryGpu();

  acfa_settings_ = LoadSettingsForGame(GameId::kAcfa, acfa_paths_.acfa_toml,
                                       acfa_paths_.f6_settings_ini);
  acfa_settings_.ssaa_auto_resolved_step = RecommendAutoSsaaStep(
      acfa_settings_.resolution_scale, gpu_info_.dedicated_vram_mb,
      acfa_settings_.ssaa_calibrated_step);

  acvd_settings_ = LoadSettingsForGame(GameId::kAcvd, acvd_paths_.acfa_toml,
                                       acvd_paths_.f6_settings_ini);

  paths_ = acfa_paths_;
  settings_ = acfa_settings_;

  LoadTabLogos();
  CreateCompositedBackground();
  BuildTabBarControls();
  BuildControls();
  SetActiveTab(GameTab::kAcfa);
  if (!updated_to_version_.empty()) {
    SetUpdateFooterStatus(L"Updated to v" + Utf8ToWide(updated_to_version_) + L" successfully!",
                          -1.0, true);
  }
  StartBackgroundUpdateCheck();
}

void LauncherWindow::OnDestroy() {
  StopGameWaitThread();
  if (extractor_.IsRunning()) {
    extractor_.Cancel();
  }
  if (updater_.IsBusy()) {
    updater_.Cancel();
  }
  DestroyResources();
}

bool LauncherWindow::IsTabEnabled(GameTab tab) const {
  // Armored Core: For Answer and Armored Core: Verdict Day are active.
  // AC4 and ACV will be enabled as their recomp launcher pages are implemented.
  return tab == GameTab::kAcfa || tab == GameTab::kAcvd;
}

void LauncherWindow::PopulateGameSpecificCombos() {
  if (combo_aa_) {
    SendMessageW(combo_aa_, CB_RESETCONTENT, 0, 0);
    if (IsAcvdActive()) {
      AddComboItem(combo_aa_, L"Original (Native FXAA)");
      AddComboItem(combo_aa_, L"SMAA 1x");
      AddComboItem(combo_aa_, L"RUBICON-SR");
    } else {
      AddComboItem(combo_aa_, L"Original MSAA");
      AddComboItem(combo_aa_, L"FXAA");
      AddComboItem(combo_aa_, L"RUBICON-SR");
    }
  }

  if (combo_shadows_) {
    SendMessageW(combo_shadows_, CB_RESETCONTENT, 0, 0);
    if (IsAcvdActive()) {
      AddComboItem(combo_shadows_, L"Original");
      AddComboItem(combo_shadows_, L"Full-Res PCF Shadows");
      AddComboItem(combo_shadows_, L"NVIDIA PCSS");
      AddComboItem(combo_shadows_, L"Clipmap VSM");
      AddComboItem(combo_shadows_, L"RT Shadows");
    } else {
      AddComboItem(combo_shadows_, L"Original");
      AddComboItem(combo_shadows_, L"2x Res Shadows + Better Filtering");
      AddComboItem(combo_shadows_, L"NVIDIA PCSS");
      AddComboItem(combo_shadows_, L"RT Shadows");
    }
  }

  if (combo_reflections_) {
    SendMessageW(combo_reflections_, CB_RESETCONTENT, 0, 0);
    if (IsAcvdActive()) {
      AddComboItem(combo_reflections_, L"Original (No SSR)");
      AddComboItem(combo_reflections_, L"SSR");
      AddComboItem(combo_reflections_, L"RT Reflections");
    } else {
      AddComboItem(combo_reflections_, L"Original (Planar Only)");
      AddComboItem(combo_reflections_, L"SSR");
      AddComboItem(combo_reflections_, L"RT Reflections");
    }
  }
}

void LauncherWindow::UpdateGameSpecificTooltips() {
  if (!tooltip_hwnd_) {
    return;
  }
  if (IsAcvdActive()) {
    UpdateControlTooltip(
        combo_aa_,
        L"Anti-aliasing mode for AC: Verdict Day (greyed out when DLSS, FSR, or XeSS is selected).\n"
        L"\u2022 Original (Native FXAA): Vanilla Xbox 360 FXAA pass.\n"
        L"\u2022 SMAA 1x: Pre-tonemap depth-predicated Subpixel Morphological AA.\n"
        L"\u2022 RUBICON-SR: Hardware-agnostic pre-tonemap HDR temporal AA.");
    UpdateControlTooltip(
        combo_upscaling_mode_,
        L"AC: Verdict Day runs DLSS (DLAA), FSR Native AA, XeSS Native AA, and RUBICON-SR "
        L"at 1:1 Native Resolution matching your selected Internal Resolution above.");
    UpdateControlTooltip(
        combo_shadows_,
        L"Controls sun shadow rendering for AC: Verdict Day.\n"
        L"\u2022 Original: Vanilla Xbox 360 CSM shadows.\n"
        L"\u2022 Full-Res PCF Shadows: Full-resolution screen-space PCF + contact shadows.\n"
        L"\u2022 NVIDIA PCSS: Full-resolution Percentage-Closer Soft Shadows + contact shadows.\n"
        L"\u2022 Clipmap VSM: Universal SM5.1 Virtual Shadow Maps.\n"
        L"\u2022 RT Shadows: Hardware DXR 1.1 Inline Ray Traced Shadows with dynamic actors.");
    UpdateControlTooltip(
        combo_reflections_,
        L"Controls solid-surface reflections for AC: Verdict Day.\n"
        L"\u2022 Original (No SSR): Vanilla Xbox 360 reflections.\n"
        L"\u2022 SSR: Stochastic Hi-Z Screen-Space Reflections.\n"
        L"\u2022 RT Reflections: Hardware DXR 1.1 Inline Ray Traced Reflections.");
    UpdateControlTooltip(
        combo_dof_,
        L"Cinematic camera focus blur for AC: Verdict Day.\n"
        L"\u2022 Original: Authentic Xbox 360 Depth of Field.\n"
        L"\u2022 OG+: Upgraded High-Res Bokeh Depth of Field.\n"
        L"\u2022 Off: Disables Depth of Field.");
    UpdateControlTooltip(
        combo_bloom_,
        L"Controls HDR glow around boosters, thrusters, and explosions.\n"
        L"\u2022 Original: Authentic Xbox 360 bloom.\n"
        L"\u2022 OG+: Upgraded 6-Mip Karis/Tent HDR Bloom.");
    UpdateControlTooltip(
        combo_low_latency_,
        L"Reduces input-to-display latency via NVIDIA Reflex (On / On + Boost) on NVIDIA GPUs.");
    UpdateControlTooltip(
        check_neural_pbr_,
        L"Neural Normal & Specular Maps (DirectML ONNX Tier-2 Refiner).\n"
        L"Automatically refines missing normal and specular maps on demand and caches them "
        L"to %APPDATA%\\ACVD-Recomp\\user\\cache.");
    UpdateControlTooltip(
        btn_bake_pbr_,
        L"AC: Verdict Day automatically generates and disk-caches DirectML Neural PBR maps "
        L"asynchronously in-game (offline pre-bake is not required).");
    UpdateControlTooltip(
        btn_import_save_,
        L"Import an existing save from an earlier ACVD-Recomp build folder, its 'user' folder, or a save folder.\n"
        L"Saves are stored centrally in %APPDATA%\\ACVD-Recomp\\user.");
  } else {
    UpdateControlTooltip(
        combo_aa_,
        L"Smooths jagged edges on mechs, geometry, and fine silhouettes (greyed out when DLSS, FSR, or XeSS is selected).\n"
        L"\u2022 Original MSAA: Native Xbox 360 2x hardware MSAA with zero blur.\n"
        L"\u2022 FXAA: Fast full-screen edge smoothing.\n"
        L"\u2022 RUBICON-SR: Hardware-agnostic D3D12 temporal AA & upscaler (works on all GPUs; configure scale in Upscaling Mode above).");
    UpdateControlTooltip(
        combo_upscaling_mode_,
        L"Selects internal render resolution relative to your target Resolution above.\n"
        L"\u2022 Performance: ~50% internal scale for maximum FPS.\n"
        L"\u2022 Balanced: ~58-63% internal scale balancing speed and clarity.\n"
        L"\u2022 Quality: ~67-75% internal scale for near-native sharpness.\n"
        L"\u2022 Native Res: Full 100% native resolution with temporal / AI anti-aliasing.");
    UpdateControlTooltip(
        combo_shadows_,
        L"Controls sun shadow resolution, filtering, and raytracing.\n"
        L"\u2022 Original: Authentic Xbox 360 1920x1920 CSM atlas & vanilla filtering.\n"
        L"\u2022 2x Res Shadows + Better Filtering: 3840x3840 4x detail atlas with crisp HW 5x5 Tent PCF.\n"
        L"\u2022 NVIDIA PCSS: 3840x3840 atlas with distance-softening Percentage-Closer Soft Shadows.\n"
        L"\u2022 RT Shadows: Hardware DXR 1.1 Inline Ray Traced Shadows with dynamic actors.");
    UpdateControlTooltip(
        combo_reflections_,
        L"Controls water planar reflections and solid-surface reflections.\n"
        L"\u2022 Original (Planar Only): Vanilla Xbox 360 planar reflections only.\n"
        L"\u2022 SSR: Upgraded half-res planar water + Stochastic Hi-Z Screen-Space Reflections on solid surfaces.\n"
        L"\u2022 RT Reflections: Upgraded planar water + Hardware DXR 1.1 Inline Ray Traced Reflections.");
    UpdateControlTooltip(
        combo_dof_,
        L"Cinematic camera focus blur and heat-haze mirage effect.\n"
        L"\u2022 Original: Authentic Xbox 360 DoF.\n"
        L"\u2022 OG+: High-resolution 2-pass bilateral Gaussian DoF with silhouette edge protection.\n"
        L"\u2022 Off: Keeps distant horizons and targets razor-sharp.");
    UpdateControlTooltip(
        combo_bloom_,
        L"Controls HDR glow around boosters, thrusters, explosions, and sunlit edges.\n"
        L"\u2022 Original: Authentic Xbox 360 160x90 bloom.\n"
        L"\u2022 OG+: High-resolution 13-tap Karis anti-flicker bloom preserving exact mission tints.");
    UpdateControlTooltip(
        combo_low_latency_,
        L"Reduces input-to-display latency by synchronizing CPU frame pacing with the GPU.\n"
        L"\u2022 NVIDIA GPUs: NVIDIA Reflex (On / On + Boost).\n"
        L"\u2022 AMD GPUs: AMD Radeon Anti-Lag 2.\n"
        L"\u2022 Intel GPUs: Intel Xe Low Latency (XeLL).");
    UpdateControlTooltip(
        check_neural_pbr_,
        L"Neural Normal & Specular Maps (Off by default).\n"
        L"Many original Xbox 360 surfaces in AC:FA lacked normal maps and some lacked specular maps. "
        L"Enabling this uses local DirectML neural models to fill in those missing normal and specular "
        L"maps for richer surface relief and lighting.\n"
        L"\u2022 Tip: Click 'Bake PBR' below to pre-generate them offline with zero in-game hitching.");
    UpdateControlTooltip(
        btn_bake_pbr_,
        L"Optional offline DirectML pass: pre-bakes neural normal & specular/roughness maps "
        L"from your local AC:FA assets into %APPDATA%\\ACFA-Recomp\\user\\cache for zero "
        L"gameplay compute hitching. Safe to cancel & resume anytime.");
    UpdateControlTooltip(
        btn_import_save_,
        L"Import an existing save from an earlier ACFA-Recomp build folder, its 'user' folder, or a save folder.\n"
        L"Saves are stored centrally in %APPDATA%\\ACFA-Recomp\\user.");
  }
}

void LauncherWindow::SetActiveTab(GameTab tab) {
  if (!IsTabEnabled(tab)) {
    return;
  }
  if (is_extracting_ || is_downloading_update_ || is_unpacking_update_ || is_game_running_) {
    return;
  }

  const bool changed = (active_tab_ != tab);
  if (changed && edit_game_path_ != nullptr) {
    // Preserve any in-progress UI edits on the outgoing tab before switching.
    if (IsAcvdActive()) {
      acvd_settings_ = GatherSettingsFromControls();
    } else {
      acfa_settings_ = GatherSettingsFromControls();
    }
  }

  active_tab_ = tab;
  paths_ = IsAcvdActive() ? acvd_paths_ : acfa_paths_;
  settings_ = IsAcvdActive() ? acvd_settings_ : acfa_settings_;

  std::error_code ec;
  acfa_exe_exists_ =
      !paths_.acfa_exe.empty() && std::filesystem::is_regular_file(paths_.acfa_exe, ec);
  ec.clear();
  rexglue_exe_exists_ =
      !paths_.rexglue_exe.empty() && std::filesystem::is_regular_file(paths_.rexglue_exe, ec);
  central_user_root_ = paths_.user_root;

  if (acfa_exe_exists_) {
    footer_engine_text_ = std::wstring(L"Engine: ") + ActiveGameExeName() + L" ready";
  } else {
    footer_engine_text_ =
        std::wstring(ActiveGameExeName()) + L" not found \u2014 build project first";
  }
  footer_config_text_ =
      L"Config: " + Utf8ToWide(PathToUtf8ForwardSlash(paths_.f6_settings_ini));

  const int page_show =
      (active_tab_ == GameTab::kAcfa || active_tab_ == GameTab::kAcvd) ? SW_SHOW : SW_HIDE;
  for (HWND ctrl : acfa_page_controls_) {
    if (ctrl) {
      ShowWindow(ctrl, page_show);
    }
  }

  const size_t idx = static_cast<size_t>(active_tab_);
  if (hwnd_ && idx < kGameTabCount) {
    SetWindowTextW(hwnd_, kGameTabs[idx].window_title);
  }

  PopulateGameSpecificCombos();
  ApplySettingsToControls(settings_);
  UpdateGameSpecificTooltips();
  RefreshInteractiveControlStates();
  UpdateFooterSummary();
  RefreshValidation();
  RefreshShaderCacheStatus();

  bool auto_migrate = !IsAcvdActive() || !acvd_save_migrated_once_;
  if (IsAcvdActive()) {
    acvd_save_migrated_once_ = true;
  }
  RefreshSaveStatus(/*attempt_auto_migrate=*/auto_migrate);

  if (changed) {
    CreateCompositedBackground();
  }

  for (HWND btn : tab_buttons_) {
    if (btn) {
      InvalidateRect(btn, nullptr, FALSE);
    }
  }
  InvalidateRectLogical(0, kPageTop, kClientLogicalW, kClientLogicalH - kPageTop);
}

void LauncherWindow::BuildTabBarControls() {
  tooltip_hwnd_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
                                  WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, CW_USEDEFAULT,
                                  CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, hwnd_, nullptr,
                                  instance_, nullptr);
  if (tooltip_hwnd_) {
    TrySetDarkTheme(tooltip_hwnd_, L"DarkMode_Explorer");
    SendMessageW(tooltip_hwnd_, TTM_SETMAXTIPWIDTH, 0, Scale(340));
    SendMessageW(tooltip_hwnd_, TTM_SETDELAYTIME, TTDT_INITIAL, 250);
    SendMessageW(tooltip_hwnd_, TTM_SETDELAYTIME, TTDT_AUTOPOP, 16000);
    SendMessageW(tooltip_hwnd_, TTM_SETDELAYTIME, TTDT_RESHOW, 100);
  }

  for (size_t i = 0; i < kGameTabCount; ++i) {
    const auto& meta = kGameTabs[i];
    const int tab_x = kTabStripMarginX + static_cast<int>(i) * (kTabW + kTabGap);
    const bool enabled = IsTabEnabled(meta.tab);
    DWORD style = WS_CHILD | WS_VISIBLE | BS_OWNERDRAW;
    if (enabled) {
      style |= WS_TABSTOP;
    } else {
      style |= WS_DISABLED;
    }

    HWND btn = CreateWindowExW(0, L"BUTTON", meta.display_name, style, Scale(tab_x),
                               Scale(kTabTop), Scale(kTabW), Scale(kTabH), hwnd_,
                               reinterpret_cast<HMENU>(static_cast<UINT_PTR>(meta.control_id)),
                               instance_, nullptr);
    SetWindowSubclass(btn, &LauncherWindow::ButtonSubclassProc, kButtonSubclassId,
                      reinterpret_cast<DWORD_PTR>(this));
    tab_buttons_[i] = btn;

    if (tooltip_hwnd_) {
      if (enabled) {
        AddControlTooltip(btn, meta.tooltip_enabled);
      } else {
        // Disabled child controls forward mouse messages to parent hwnd_, so a parent rect
        // tooltip reliably shows the "Coming Soon" hint when hovering greyed-out game tabs.
        AddRectTooltip(static_cast<UINT_PTR>(1900 + i),
                       ScaleRect(tab_x, kTabTop, kTabW, kTabH), meta.tooltip_disabled);
      }
    }
  }
}

void LauncherWindow::BuildControls() {
  acfa_page_controls_.clear();

  auto register_acfa_ctrl = [this](HWND h) -> HWND {
    if (h) {
      acfa_page_controls_.push_back(h);
    }
    return h;
  };

  auto make_btn = [this, &register_acfa_ctrl](WORD id, const wchar_t* text, int x, int y, int w,
                                              int h) -> HWND {
    HWND btn = CreateWindowExW(0, L"BUTTON", text,
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, Scale(x),
                               Scale(y), Scale(w), Scale(h), hwnd_,
                               reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), instance_,
                               nullptr);
    SetWindowSubclass(btn, &LauncherWindow::ButtonSubclassProc, kButtonSubclassId,
                      reinterpret_cast<DWORD_PTR>(this));
    return register_acfa_ctrl(btn);
  };

  auto make_combo = [this, &register_acfa_ctrl](WORD id, int x, int y, int w, int drop_h) -> HWND {
    HWND combo = CreateWindowExW(0, L"COMBOBOX", L"",
                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST,
                                 Scale(x), Scale(y), Scale(w), Scale(drop_h), hwnd_,
                                 reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), instance_,
                                 nullptr);
    SendMessageW(combo, WM_SETFONT, reinterpret_cast<WPARAM>(font_body_), TRUE);
    TrySetDarkTheme(combo, L"DarkMode_CFD");
    return register_acfa_ctrl(combo);
  };

  auto make_check = [this, &register_acfa_ctrl](WORD id, const wchar_t* text, int x, int y, int w,
                                                int h) -> HWND {
    HWND chk = CreateWindowExW(0, L"BUTTON", text,
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, Scale(x),
                               Scale(y), Scale(w), Scale(h), hwnd_,
                               reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), instance_,
                               nullptr);
    SetWindowSubclass(chk, &LauncherWindow::ButtonSubclassProc, kButtonSubclassId,
                      reinterpret_cast<DWORD_PTR>(this));
    return register_acfa_ctrl(chk);
  };

  // --- Card 1: GAME FILES ---
  edit_game_path_ = register_acfa_ctrl(CreateWindowExW(
      0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, Scale(449),
      Scale(kCard1Y + 67), Scale(432), Scale(18), hwnd_,
      reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdEditGamePath)), instance_, nullptr));
  SendMessageW(edit_game_path_, WM_SETFONT, reinterpret_cast<WPARAM>(font_body_), TRUE);
  TrySetDarkTheme(edit_game_path_, L"DarkMode_CFD");

  btn_browse_iso_ = make_btn(kIdBtnBrowseIso, L"Browse ISO / XISO...", 442, kCard1Y + 96, 158, 28);
  btn_browse_folder_ =
      make_btn(kIdBtnBrowseFolder, L"Browse Folder...", 608, kCard1Y + 96, 134, 28);
  btn_extract_ = make_btn(kIdBtnExtract, L"Extract ISO...", 750, kCard1Y + 96, 138, 28);

  // --- Card 2: GRAPHICS & DISPLAY ---
  combo_resolution_ = make_combo(kIdComboResolution, 632, kGraphicsRowY0 + (kGraphicsRowStep * 0), 256, 220);
  AddComboItem(combo_resolution_, L"720p (1x Native)");
  AddComboItem(combo_resolution_, L"1280x800 (Steam Deck)");
  AddComboItem(combo_resolution_, L"900p (1.25x)");
  AddComboItem(combo_resolution_, L"1080p (1.5x)");
  AddComboItem(combo_resolution_, L"1440p (2x)");
  AddComboItem(combo_resolution_, L"2160p / 4K (3x)");

  combo_upscaling_ = make_combo(kIdComboUpscaling, 632, kGraphicsRowY0 + (kGraphicsRowStep * 1), 256, 200);
  AddComboItem(combo_upscaling_, L"Off");
  AddComboItem(combo_upscaling_, L"NVIDIA DLSS");
  AddComboItem(combo_upscaling_, L"AMD FSR (4 / 3.1)");
  AddComboItem(combo_upscaling_, L"Intel XeSS");

  combo_upscaling_mode_ = make_combo(kIdComboUpscalingMode, 632, kGraphicsRowY0 + (kGraphicsRowStep * 2), 256, 180);
  AddComboItem(combo_upscaling_mode_, L"Performance");
  AddComboItem(combo_upscaling_mode_, L"Balanced");
  AddComboItem(combo_upscaling_mode_, L"Quality");
  AddComboItem(combo_upscaling_mode_, L"Native Res (DLAA)");

  combo_aa_ = make_combo(kIdComboAa, 632, kGraphicsRowY0 + (kGraphicsRowStep * 3), 256, 180);
  AddComboItem(combo_aa_, L"Original MSAA");
  AddComboItem(combo_aa_, L"FXAA");
  AddComboItem(combo_aa_, L"RUBICON-SR");

  combo_ao_ = make_combo(kIdComboAo, 632, kGraphicsRowY0 + (kGraphicsRowStep * 4), 256, 160);
  AddComboItem(combo_ao_, L"Original (No AO)");
  AddComboItem(combo_ao_, L"GTAO");
  AddComboItem(combo_ao_, L"RTAO");

  combo_gi_ = make_combo(kIdComboGi, 632, kGraphicsRowY0 + (kGraphicsRowStep * 5), 256, 160);
  AddComboItem(combo_gi_, L"Original (No GI)");
  AddComboItem(combo_gi_, L"RUBICON-GI");
  AddComboItem(combo_gi_, L"RTGI");

  combo_shadows_ = make_combo(kIdComboShadows, 632, kGraphicsRowY0 + (kGraphicsRowStep * 6), 256, 180);
  AddComboItem(combo_shadows_, L"Original");
  AddComboItem(combo_shadows_, L"2x Res Shadows + Better Filtering");
  AddComboItem(combo_shadows_, L"NVIDIA PCSS");
  AddComboItem(combo_shadows_, L"RT Shadows");

  combo_reflections_ = make_combo(kIdComboReflections, 632, kGraphicsRowY0 + (kGraphicsRowStep * 7), 256, 160);
  AddComboItem(combo_reflections_, L"Original (Planar Only)");
  AddComboItem(combo_reflections_, L"SSR");
  AddComboItem(combo_reflections_, L"RT Reflections");

  combo_dof_ = make_combo(kIdComboDof, 632, kGraphicsRowY0 + (kGraphicsRowStep * 8), 256, 160);
  AddComboItem(combo_dof_, L"Original");
  AddComboItem(combo_dof_, L"OG+");
  AddComboItem(combo_dof_, L"Off");

  combo_bloom_ = make_combo(kIdComboBloom, 632, kGraphicsRowY0 + (kGraphicsRowStep * 9), 256, 160);
  AddComboItem(combo_bloom_, L"Original");
  AddComboItem(combo_bloom_, L"OG+");

  combo_shading_ = make_combo(kIdComboShading, 632, kGraphicsRowY0 + (kGraphicsRowStep * 10), 256, 160);
  AddComboItem(combo_shading_, L"Original (Unnormalized Phong)");
  AddComboItem(combo_shading_, L"GGX Diffuse/Specular");

  combo_aniso_ = make_combo(kIdComboAniso, 632, kGraphicsRowY0 + (kGraphicsRowStep * 11), 256, 160);
  AddComboItem(combo_aniso_, L"Off");
  AddComboItem(combo_aniso_, L"4x");
  AddComboItem(combo_aniso_, L"8x");
  AddComboItem(combo_aniso_, L"16x");

  combo_low_latency_ = register_acfa_ctrl(CreateWindowExW(
      0, L"COMBOBOX", L"",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED |
          CBS_HASSTRINGS,
      Scale(632), Scale(kGraphicsRowY0 + (kGraphicsRowStep * 12)), Scale(256), Scale(200), hwnd_,
      reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdComboLowLatency)), instance_, nullptr));
  SendMessageW(combo_low_latency_, WM_SETFONT, reinterpret_cast<WPARAM>(font_body_), TRUE);
  TrySetDarkTheme(combo_low_latency_, L"DarkMode_CFD");
  if (combo_resolution_) {
    const LRESULT edit_h =
        SendMessageW(combo_resolution_, CB_GETITEMHEIGHT, static_cast<WPARAM>(-1), 0);
    const LRESULT list_h = SendMessageW(combo_resolution_, CB_GETITEMHEIGHT, 0, 0);
    if (edit_h > 0) {
      SendMessageW(combo_low_latency_, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), edit_h);
    }
    if (list_h > 0) {
      SendMessageW(combo_low_latency_, CB_SETITEMHEIGHT, 0, list_h);
    }
  }
  AddComboItem(combo_low_latency_, L"Off");
  AddComboItem(combo_low_latency_, L"NVIDIA Reflex");
  AddComboItem(combo_low_latency_, L"NVIDIA Reflex + Boost");
  AddComboItem(combo_low_latency_, L"AMD Anti-Lag 2");
  AddComboItem(combo_low_latency_, L"Intel XeLL");
  {
    COMBOBOXINFO cbi{};
    cbi.cbSize = sizeof(cbi);
    if (GetComboBoxInfo(combo_low_latency_, &cbi) && cbi.hwndList) {
      SetWindowSubclass(cbi.hwndList, &LauncherWindow::LowLatencyListSubclassProc,
                        kLowLatencyListSubclassId, reinterpret_cast<DWORD_PTR>(this));
    }
  }

  check_vsync_ = make_check(kIdCheckVsync, L"VSync", 442, kCard2Y + 353, 190, 18);
  check_added_pointlights_ =
      make_check(kIdCheckAddedPointlights, L"Added Dynamic Pointlights", 646, kCard2Y + 353, 240, 18);
  check_neural_pbr_ =
      make_check(kIdCheckNeuralPbr, L"Neural Normal & Spec Maps", 442, kCard2Y + 372, 198, 18);
  check_volfog_ = make_check(kIdCheckVolfog, L"Volumetric Fog (Exp.)", 646, kCard2Y + 372, 240, 18);

  // --- Hover Tooltips for all Graphics Options ---
  if (tooltip_hwnd_) {

    constexpr const wchar_t* kTipResolution =
        L"Renders the game internally before scaling to your display.\n"
        L"\u2022 720p (1x Native): Original Xbox 360 resolution; lowest GPU load.\n"
        L"\u2022 1280x800 (Steam Deck): 16:10 display output with crisp 1x1.25 internal res.\n"
        L"\u2022 900p (1.25x): Subtle sharpness boost with low GPU overhead.\n"
        L"\u2022 1080p (1.5x): Great balance for 1080p monitors.\n"
        L"\u2022 1440p (2x): Sharp image with great performance (Recommended).\n"
        L"\u2022 2160p / 4K (3x): Ultra-crisp detail and edges; highest GPU load.";
    constexpr const wchar_t* kTipUpscaling =
        L"AI / vendor temporal upscaling & anti-aliasing (greys out standard Anti-Aliasing).\n"
        L"\u2022 Off: Use the Anti-Aliasing dropdown below (Original MSAA, FXAA, or RUBICON-SR).\n"
        L"\u2022 NVIDIA DLSS: AI Super Resolution & DLAA via NVIDIA Streamline.\n"
        L"\u2022 AMD FSR (4 / 3.1): FidelityFX SDK 2.4 upscaling & Native AA.\n"
        L"\u2022 Intel XeSS: AI upscaling & Native AA (XMX on Intel Arc, DP4a cross-vendor).";
    constexpr const wchar_t* kTipUpscalingMode =
        L"Selects internal render resolution relative to your target Resolution above.\n"
        L"\u2022 Performance: ~50% internal scale for maximum FPS.\n"
        L"\u2022 Balanced: ~58-63% internal scale balancing speed and clarity.\n"
        L"\u2022 Quality: ~67-75% internal scale for near-native sharpness.\n"
        L"\u2022 Native Res: Full 100% native resolution with temporal / AI anti-aliasing.";
    constexpr const wchar_t* kTipAa =
        L"Smooths jagged edges on mechs, geometry, and fine silhouettes (greyed out when DLSS, FSR, or XeSS is selected).\n"
        L"\u2022 Original MSAA: Native Xbox 360 2x hardware MSAA with zero blur.\n"
        L"\u2022 FXAA: Fast full-screen edge smoothing.\n"
        L"\u2022 RUBICON-SR: Hardware-agnostic D3D12 temporal AA & upscaler (works on all GPUs; configure scale in Upscaling Mode above).";
    constexpr const wchar_t* kTipAo =
        L"Adds realistic soft contact shading in crevices, joints, and corners.\n"
        L"\u2022 Original (No AO): Vanilla Xbox 360 lighting with no extra AO pass.\n"
        L"\u2022 GTAO: Enhanced screen-space Bitmask GTAO.\n"
        L"\u2022 RTAO: Hardware DXR 1.1 Dual-Band Ray Traced Ambient Occlusion (falls back to GTAO on non-DXR GPUs).";
    constexpr const wchar_t* kTipGi =
        L"Adds indirect bounce lighting from sunlight, sky, and colored surfaces.\n"
        L"\u2022 Original (No GI): Vanilla Xbox 360 ambient lighting.\n"
        L"\u2022 RUBICON-GI: Fast cross-vendor SHaRC world hash-grid + near bounce GI (Recommended default).\n"
        L"\u2022 RTGI: Hardware DXR 1.1 Screen-Probe L1-SH Ray Traced Global Illumination.";
    constexpr const wchar_t* kTipShadows =
        L"Controls sun shadow resolution, filtering, and raytracing.\n"
        L"\u2022 Original: Authentic Xbox 360 1920x1920 CSM atlas & vanilla filtering.\n"
        L"\u2022 2x Res Shadows + Better Filtering: 3840x3840 4x detail atlas with crisp HW 5x5 Tent PCF.\n"
        L"\u2022 NVIDIA PCSS: 3840x3840 atlas with distance-softening Percentage-Closer Soft Shadows.\n"
        L"\u2022 RT Shadows: Hardware DXR 1.1 Inline Ray Traced Shadows with dynamic actors.";
    constexpr const wchar_t* kTipReflections =
        L"Controls water planar reflections and solid-surface reflections.\n"
        L"\u2022 Original (Planar Only): Vanilla Xbox 360 planar reflections only.\n"
        L"\u2022 SSR: Upgraded half-res planar water + Stochastic Hi-Z Screen-Space Reflections on solid surfaces.\n"
        L"\u2022 RT Reflections: Upgraded planar water + Hardware DXR 1.1 Inline Ray Traced Reflections.";
    constexpr const wchar_t* kTipDof =
        L"Cinematic camera focus blur and heat-haze mirage effect.\n"
        L"\u2022 Original: Authentic Xbox 360 DoF.\n"
        L"\u2022 OG+: High-resolution 2-pass bilateral Gaussian DoF with silhouette edge protection.\n"
        L"\u2022 Off: Keeps distant horizons and targets razor-sharp.";
    constexpr const wchar_t* kTipBloom =
        L"Controls HDR glow around boosters, thrusters, explosions, and sunlit edges.\n"
        L"\u2022 Original: Authentic Xbox 360 160x90 bloom.\n"
        L"\u2022 OG+: High-resolution 13-tap Karis anti-flicker bloom preserving exact mission tints.";
    constexpr const wchar_t* kTipShading =
        L"Controls how light reflects off armor, mechs, and environments.\n"
        L"\u2022 Original (Unnormalized Phong): Classic Xbox 360 specular highlights.\n"
        L"\u2022 GGX Diffuse/Specular: Physically-based lighting with realistic metallic sheen and softer falloff.";
    constexpr const wchar_t* kTipAniso =
        L"Sharpens ground, road, and armor textures viewed at steep angles.\n"
        L"\u2022 Off: Vanilla filtering.\n"
        L"\u2022 4x / 8x / 16x: Progressively crisper angled textures; 16x is virtually free on modern GPUs.";
    constexpr const wchar_t* kTipLowLatency =
        L"Reduces input-to-display latency by synchronizing CPU frame pacing with the GPU.\n"
        L"\u2022 NVIDIA GPUs: NVIDIA Reflex (On / On + Boost).\n"
        L"\u2022 AMD GPUs: AMD Radeon Anti-Lag 2.\n"
        L"\u2022 Intel GPUs: Intel Xe Low Latency (XeLL).";
    constexpr const wchar_t* kTipVsync =
        L"Syncs frame delivery to your monitor's refresh rate to prevent screen tearing.";
    constexpr const wchar_t* kTipVolfog =
        L"Experimental volumetric atmosphere with real-time sun light shafts (Off by default).";
    constexpr const wchar_t* kTipNeuralPbr =
        L"Neural Normal & Specular Maps (Off by default).\n"
        L"Many original Xbox 360 surfaces in AC:FA lacked normal maps and some lacked specular maps. "
        L"Enabling this uses local DirectML neural models to fill in those missing normal and specular "
        L"maps for richer surface relief and lighting.\n"
        L"\u2022 Tip: Click 'Bake PBR' below to pre-generate them offline with zero in-game hitching.";
    constexpr const wchar_t* kTipAddedPointlights =
        L"Enables custom per-map Forward+ dynamic point lights saved via the F6 Mod Menu.";

    AddControlTooltip(combo_resolution_, kTipResolution);
    AddControlTooltip(combo_upscaling_, kTipUpscaling);
    AddControlTooltip(combo_upscaling_mode_, kTipUpscalingMode);
    AddControlTooltip(combo_aa_, kTipAa);
    AddControlTooltip(combo_ao_, kTipAo);
    AddControlTooltip(combo_gi_, kTipGi);
    AddControlTooltip(combo_shadows_, kTipShadows);
    AddControlTooltip(combo_reflections_, kTipReflections);
    AddControlTooltip(combo_dof_, kTipDof);
    AddControlTooltip(combo_bloom_, kTipBloom);
    AddControlTooltip(combo_shading_, kTipShading);
    AddControlTooltip(combo_aniso_, kTipAniso);
    AddControlTooltip(combo_low_latency_, kTipLowLatency);

    const wchar_t* label_tips[] = {
        kTipResolution, kTipUpscaling,   kTipUpscalingMode, kTipAa,       kTipAo,
        kTipGi,         kTipShadows,     kTipReflections,   kTipDof,      kTipBloom,
        kTipShading,    kTipAniso,       kTipLowLatency,
    };
    for (int i = 0; i < 13; ++i) {
      AddRectTooltip(static_cast<UINT_PTR>(2000 + i),
                     ScaleRect(442, kGraphicsRowY0 + (kGraphicsRowStep * i), 188, 22),
                     label_tips[i]);
    }

    AddControlTooltip(check_vsync_, kTipVsync);
    AddControlTooltip(check_volfog_, kTipVolfog);
    AddControlTooltip(check_neural_pbr_, kTipNeuralPbr);
    AddControlTooltip(check_added_pointlights_, kTipAddedPointlights);
  }

  // --- Card 3: Shader Cache & Neural PBR Buttons ---
  btn_compile_shaders_ = make_btn(kIdBtnCompileShaders, L"Compile Shaders",
                                  kRightColX + kRightColW - 216, kShaderCardY + 7, 124, 32);
  btn_bake_pbr_ = make_btn(kIdBtnBakePbr, L"Bake PBR",
                           kRightColX + kRightColW - 86, kShaderCardY + 7, 78, 32);

  // --- Action Row ---
  btn_report_bug_ = make_btn(kIdBtnReportBug, L"Report a Bug",
                             kFooterPillX, kActionRowY, 132, kActionRowH);
  btn_patreon_ = make_btn(kIdBtnPatreon, L"Patreon",
                          kFooterPillX + 140, kActionRowY, 125, kActionRowH);
  btn_kofi_ = make_btn(kIdBtnKofi, L"Ko-fi",
                       kFooterPillX + 273, kActionRowY, 125, kActionRowH);
  btn_update_ = make_btn(kIdBtnUpdate, L"Check Updates", 426, kActionRowY, 118, kActionRowH);
  btn_revert_version_ =
      make_btn(kIdBtnRevertVersion, L"Revert Build", 550, kActionRowY, 102, kActionRowH);
  btn_save_ = make_btn(kIdBtnSave, L"Save Config", 658, kActionRowY, 88, kActionRowH);
  btn_play_ = make_btn(kIdBtnPlay, L"PLAY", 752, kActionRowY, 152, kActionRowH);

  // --- Save Data Pill Button ---
  btn_import_save_ = make_btn(kIdBtnImportSave, L"Import Save...",
                              kSavePillX + kSavePillW - 134, kSavePillY + 7, 126, 30);

  if (tooltip_hwnd_) {
    AddControlTooltip(
        btn_compile_shaders_,
        L"Precompiles all AC:FA Xbox 360 shaders, G-Buffer MRT, Z-Prepass, and Landscape "
        L"Hardware Tessellation PSOs into your local D3D12 pipeline library.");
    AddControlTooltip(
        btn_bake_pbr_,
        L"Optional offline DirectML pass: pre-bakes neural normal & specular/roughness maps "
        L"from your local AC:FA assets into %APPDATA%\\ACFA-Recomp\\user\\cache for zero "
        L"gameplay compute hitching. Safe to cancel & resume anytime.");
    AddControlTooltip(
        btn_report_bug_,
        L"Opens the GitHub Issues page (fromsoftserve/ACFA-Recomp) in your browser to report a bug.");
    AddControlTooltip(
        btn_patreon_,
        L"Support development on Patreon (https://www.patreon.com/c/fromsoftserve).");
    AddControlTooltip(
        btn_kofi_,
        L"Support development on Ko-fi (https://ko-fi.com/fromsoftserve).");
    AddControlTooltip(
        btn_update_,
        L"Checks GitHub Releases (fromsoftserve/ACFA-Recomp) for a newer version.\n"
        L"Downloads, unpacks, and relaunches automatically while preserving your config and saves.");
    AddControlTooltip(
        btn_revert_version_,
        L"Browse and install a prior build from GitHub Releases if you run into issues with the "
        L"latest version.\nDownloads, installs, and relaunches automatically while preserving "
        L"your config and saves.");
    AddControlTooltip(
        btn_import_save_,
        L"Import an existing save from an earlier ACFA-Recomp build folder, its 'user' folder, or a save folder.\n"
        L"Saves are stored centrally in %APPDATA%\\ACFA-Recomp\\user.");
  }
}

void LauncherWindow::ApplySettingsToControls(const LauncherSettings& settings) {
  updating_path_text_ = true;
  SetWindowTextW(edit_game_path_, Utf8ToWide(settings.game_root).c_str());
  updating_path_text_ = false;

  int res_idx = 4;
  switch (settings.resolution_scale) {
    case ResolutionScale::k720p_1x:
      res_idx = 0;
      break;
    case ResolutionScale::k800p_SteamDeck:
      res_idx = 1;
      break;
    case ResolutionScale::k900p_1_25x:
      res_idx = 2;
      break;
    case ResolutionScale::k1080p_1_5x:
      res_idx = 3;
      break;
    case ResolutionScale::k1440p_2x:
      res_idx = 4;
      break;
    case ResolutionScale::k2160p_3x:
      res_idx = 5;
      break;
  }
  SetComboSelection(combo_resolution_, res_idx);

  int up_idx = 0;
  switch (settings.upscaler_backend) {
    case UpscalerBackend::kDlss:
      up_idx = 1;
      break;
    case UpscalerBackend::kFsr:
      up_idx = 2;
      break;
    case UpscalerBackend::kXess:
      up_idx = 3;
      break;
    case UpscalerBackend::kRubiconSr:
    case UpscalerBackend::kOff:
    default:
      up_idx = 0;
      break;
  }
  if (up_idx == 1 && gpu_info_.valid && !gpu_info_.IsNvidia()) {
    up_idx = 0;
  }
  SetComboSelection(combo_upscaling_, up_idx);
  SetComboSelection(combo_upscaling_mode_,
                    IsAcvdActive()
                        ? 3
                        : std::clamp(static_cast<int>(settings.upscaler_mode), 0, 3));

  int aa_idx = 0;
  if (settings.upscaler_backend == UpscalerBackend::kRubiconSr ||
      settings.aa_mode == AaMode::kRubiconSr) {
    aa_idx = 2;
  } else if (IsAcvdActive()) {
    aa_idx = (settings.aa_mode == AaMode::kSmaa) ? 1 : 0;
  } else if (settings.aa_mode == AaMode::kFxaa) {
    aa_idx = 1;
  } else {
    aa_idx = 0;
  }
  SetComboSelection(combo_aa_, aa_idx);
  SyncUpscalingModeLabels();

  int ao_idx = std::clamp(static_cast<int>(settings.ao_mode), 0, 2);
  int gi_idx = std::clamp(static_cast<int>(settings.gi_mode), 0, 2);
  int sh_idx = 0;
  if (IsAcvdActive()) {
    switch (settings.shadow_mode) {
      case ShadowMode::kOriginal:
        sh_idx = 0;
        break;
      case ShadowMode::kEnhanced2x:
        sh_idx = 1;
        break;
      case ShadowMode::kNvidiaPcss:
        sh_idx = 2;
        break;
      case ShadowMode::kClipmapVsm:
        sh_idx = 3;
        break;
      case ShadowMode::kRtShadows:
        sh_idx = 4;
        break;
    }
  } else {
    sh_idx = std::clamp(static_cast<int>(settings.shadow_mode), 0, 3);
  }
  int refl_idx = std::clamp(static_cast<int>(settings.reflection_mode), 0, 2);
  if (gpu_info_.valid && !gpu_info_.dxr_inline_supported) {
    if (ao_idx == 2) ao_idx = 1;                  // RTAO -> GTAO
    if (gi_idx == 2) gi_idx = 1;                  // RTGI -> RUBICON-GI
    if (IsAcvdActive()) {
      if (sh_idx == 4) sh_idx = 2;                // RT Shadows -> PCSS
    } else {
      if (sh_idx == 3) sh_idx = 1;                // RT Shadows -> Enhanced 2x
    }
    if (refl_idx == 2) refl_idx = 1;              // RTR -> SSR
  }
  SetComboSelection(combo_ao_, ao_idx);
  SetComboSelection(combo_gi_, gi_idx);
  SetComboSelection(combo_shadows_, sh_idx);
  SetComboSelection(combo_reflections_, refl_idx);
  SetComboSelection(combo_dof_, std::clamp(static_cast<int>(settings.dof_mode), 0, 2));
  SetComboSelection(combo_bloom_, std::clamp(static_cast<int>(settings.bloom_mode), 0, 1));
  SetComboSelection(combo_shading_, settings.shading_model == ShadingModel::kGgx ? 1 : 0);

  int aniso_idx = 3;
  switch (settings.aniso_mode) {
    case AnisoMode::kOff:
      aniso_idx = 0;
      break;
    case AnisoMode::k4x:
      aniso_idx = 1;
      break;
    case AnisoMode::k8x:
      aniso_idx = 2;
      break;
    case AnisoMode::k16x:
      aniso_idx = 3;
      break;
  }
  SetComboSelection(combo_aniso_, aniso_idx);

  int ll_idx = std::clamp(static_cast<int>(settings.low_latency_mode), 0, 4);
  if (!IsLowLatencyItemEnabled(ll_idx)) {
    ll_idx = 0;
  }
  last_valid_low_latency_idx_ = ll_idx;
  SetComboSelection(combo_low_latency_, ll_idx);

  vsync_checked_ = settings.vsync;
  volfog_checked_ = settings.volumetric_fog;
  neural_pbr_checked_ = settings.neural_pbr_maps;
  added_pointlights_checked_ = settings.added_dynamic_pointlights;
  InvalidateRect(check_vsync_, nullptr, FALSE);
  InvalidateRect(check_volfog_, nullptr, FALSE);
  InvalidateRect(check_neural_pbr_, nullptr, FALSE);
  InvalidateRect(check_added_pointlights_, nullptr, FALSE);
}

LauncherSettings LauncherWindow::GatherSettingsFromControls() const {
  LauncherSettings out = settings_;
  const std::wstring path_w = GetControlText(edit_game_path_);
  out.game_root = PathToUtf8ForwardSlash(PathFromUtf8(WideToUtf8(path_w)));

  switch (GetComboSelection(combo_resolution_, 4)) {
    case 0:
      out.resolution_scale = ResolutionScale::k720p_1x;
      break;
    case 1:
      out.resolution_scale = ResolutionScale::k800p_SteamDeck;
      break;
    case 2:
      out.resolution_scale = ResolutionScale::k900p_1_25x;
      break;
    case 3:
      out.resolution_scale = ResolutionScale::k1080p_1_5x;
      break;
    case 5:
      out.resolution_scale = ResolutionScale::k2160p_3x;
      break;
    default:
      out.resolution_scale = ResolutionScale::k1440p_2x;
      break;
  }

  const int up_sel = GetComboSelection(combo_upscaling_, 0);
  const int aa_sel = GetComboSelection(combo_aa_, 0);
  switch (up_sel) {
    case 1:
      out.upscaler_backend = UpscalerBackend::kDlss;
      break;
    case 2:
      out.upscaler_backend = UpscalerBackend::kFsr;
      break;
    case 3:
      out.upscaler_backend = UpscalerBackend::kXess;
      break;
    default:
      out.upscaler_backend =
          (aa_sel == 2) ? UpscalerBackend::kRubiconSr : UpscalerBackend::kOff;
      break;
  }

  if (IsAcvdActive()) {
    out.upscaler_mode = UpscalerMode::kNativeRes;
  } else {
    switch (GetComboSelection(combo_upscaling_mode_, 2)) {
      case 0:
        out.upscaler_mode = UpscalerMode::kPerformance;
        break;
      case 1:
        out.upscaler_mode = UpscalerMode::kBalanced;
        break;
      case 3:
        out.upscaler_mode = UpscalerMode::kNativeRes;
        break;
      default:
        out.upscaler_mode = UpscalerMode::kQuality;
        break;
    }
  }

  switch (aa_sel) {
    case 1:
      out.aa_mode = IsAcvdActive() ? AaMode::kSmaa : AaMode::kFxaa;
      break;
    case 2:
      out.aa_mode = AaMode::kRubiconSr;
      break;
    default:
      out.aa_mode = AaMode::kMsaaOriginal;
      break;
  }

  out.ssaa_auto_resolved_step = RecommendAutoSsaaStep(
      out.resolution_scale, gpu_info_.dedicated_vram_mb, settings_.ssaa_calibrated_step);

  out.ao_mode = static_cast<AoMode>(std::clamp(GetComboSelection(combo_ao_, 1), 0, 2));
  out.gi_mode = static_cast<GiMode>(std::clamp(GetComboSelection(combo_gi_, 1), 0, 2));
  if (IsAcvdActive()) {
    switch (GetComboSelection(combo_shadows_, 2)) {
      case 0:
        out.shadow_mode = ShadowMode::kOriginal;
        break;
      case 1:
        out.shadow_mode = ShadowMode::kEnhanced2x;
        break;
      case 3:
        out.shadow_mode = ShadowMode::kClipmapVsm;
        break;
      case 4:
        out.shadow_mode = ShadowMode::kRtShadows;
        break;
      default:
        out.shadow_mode = ShadowMode::kNvidiaPcss;
        break;
    }
  } else {
    out.shadow_mode =
        static_cast<ShadowMode>(std::clamp(GetComboSelection(combo_shadows_, 1), 0, 3));
  }
  out.shadow_resolution = (out.shadow_mode == ShadowMode::kOriginal)
                              ? ShadowResolution::kOriginal1920
                              : ShadowResolution::k2x3840;
  out.nvidia_pcss = (out.shadow_mode == ShadowMode::kNvidiaPcss);

  out.reflection_mode =
      static_cast<ReflectionMode>(std::clamp(GetComboSelection(combo_reflections_, 1), 0, 2));
  out.improved_planar_reflections = (out.reflection_mode != ReflectionMode::kOriginalPlanar);

  out.dof_mode = static_cast<DofMode>(std::clamp(GetComboSelection(combo_dof_, 0), 0, 2));
  out.depth_of_field = (out.dof_mode != DofMode::kOff);

  out.bloom_mode = static_cast<BloomMode>(std::clamp(GetComboSelection(combo_bloom_, 0), 0, 1));

  out.shading_model =
      GetComboSelection(combo_shading_, 1) == 1 ? ShadingModel::kGgx : ShadingModel::kOriginalPhong;

  switch (GetComboSelection(combo_aniso_, 3)) {
    case 0:
      out.aniso_mode = AnisoMode::kOff;
      break;
    case 1:
      out.aniso_mode = AnisoMode::k4x;
      break;
    case 2:
      out.aniso_mode = AnisoMode::k8x;
      break;
    default:
      out.aniso_mode = AnisoMode::k16x;
      break;
  }

  switch (GetComboSelection(combo_low_latency_, 0)) {
    case 1:
      out.low_latency_mode = LowLatencyMode::kOn;
      break;
    case 2:
      out.low_latency_mode = LowLatencyMode::kOnBoost;
      break;
    case 3:
      out.low_latency_mode = LowLatencyMode::kAntiLag2;
      break;
    case 4:
      out.low_latency_mode = LowLatencyMode::kXell;
      break;
    default:
      out.low_latency_mode = LowLatencyMode::kOff;
      break;
  }

  out.vsync = vsync_checked_;
  out.volumetric_fog = volfog_checked_;
  out.neural_pbr_maps = neural_pbr_checked_;
  out.added_dynamic_pointlights = added_pointlights_checked_;
  return out;
}

void LauncherWindow::RefreshValidation() {
  const std::wstring path_w = GetControlText(edit_game_path_);
  const std::filesystem::path source_path = PathFromUtf8(WideToUtf8(path_w));

  if (path_w.empty()) {
    validation_ = ValidationResult{};
    const std::wstring title =
        std::wstring(L"Select ") + ActiveGameShortName() + L" ISO, XISO, or Folder";
    const std::wstring detail = std::wstring(L"Choose your legally owned ") +
                                ActiveGameDisplayName() +
                                L" disc image or extracted folder.";
    SetStatusText(title, detail, kColorStatusWarn);
  } else {
    validation_ = ValidateGameSource(source_path, IsAcvdActive() ? "AC:VD" : "AC:FA");
    if (validation_.valid) {
      SetStatusText(Utf8ToWide(validation_.status_title), Utf8ToWide(validation_.status_detail),
                    kColorStatusReady);
    } else {
      const std::wstring title = validation_.status_title.empty()
                                     ? L"Invalid Game Files"
                                     : Utf8ToWide(validation_.status_title);
      const std::wstring detail = validation_.status_detail.empty()
                                      ? L"Expected an Xbox 360 ISO/XISO or extracted folder with default.xex."
                                      : Utf8ToWide(validation_.status_detail);
      SetStatusText(title, detail, kColorStatusInvalid);
    }
  }

  RefreshExtractButtonState();
}

void LauncherWindow::SyncUpscalingModeLabels() {
  if (!combo_upscaling_ || !combo_upscaling_mode_) {
    return;
  }
  const int up_sel = GetComboSelection(combo_upscaling_, 0);
  const int aa_sel = combo_aa_ ? GetComboSelection(combo_aa_, 0) : 0;
  const int cur_mode_sel = GetComboSelection(combo_upscaling_mode_, 2);
  const wchar_t* native_label = L"Native Res (DLAA)";
  if (up_sel == 2) {
    native_label = L"Native Res (FSR Native AA)";
  } else if (up_sel == 3) {
    native_label = L"Native Res (XeSS Native AA)";
  } else if (up_sel == 0 && aa_sel == 2) {
    native_label = L"Native Res (RUBICON-AA)";
  }
  if (SendMessageW(combo_upscaling_mode_, CB_GETCOUNT, 0, 0) >= 4) {
    SendMessageW(combo_upscaling_mode_, CB_DELETESTRING, 3, 0);
  }
  SendMessageW(combo_upscaling_mode_, CB_INSERTSTRING, 3,
               reinterpret_cast<LPARAM>(native_label));
  SetComboSelection(combo_upscaling_mode_, std::clamp(cur_mode_sel, 0, 3));
}

void LauncherWindow::UpdateFooterSummary() {
  if (!combo_resolution_ || !combo_aa_) {
    return;
  }
  const LauncherSettings cur = GatherSettingsFromControls();
  if (cur.upscaler_backend != UpscalerBackend::kOff) {
    const EffectiveResolution eff = ComputeEffectiveResolution(
        cur.resolution_scale, cur.aa_mode, cur.ssaa_auto_resolved_step, cur.upscaler_backend,
        cur.upscaler_mode);
    const bool is_dlss = (cur.upscaler_backend == UpscalerBackend::kDlss);
    const bool is_fsr = (cur.upscaler_backend == UpscalerBackend::kFsr);
    const bool is_xess = (cur.upscaler_backend == UpscalerBackend::kXess);
    const bool is_native = (eff.width == eff.target_width && eff.height == eff.target_height);
    auto mode_label = [](UpscalerMode m) -> const wchar_t* {
      switch (m) {
        case UpscalerMode::kPerformance:
          return L"Performance";
        case UpscalerMode::kBalanced:
          return L"Balanced";
        case UpscalerMode::kQuality:
          return L"Quality";
        case UpscalerMode::kNativeRes:
          return L"Native Res";
      }
      return L"Quality";
    };
    if (is_native) {
      const wchar_t* native_prefix = is_dlss ? L"DLSS Native Res (DLAA): "
                                             : (is_fsr ? L"FSR Native Res (Native AA): "
                                                       : (is_xess ? L"XeSS Native Res (Native AA): "
                                                                  : L"RUBICON-SR Native Res: "));
      footer_config_text_ = std::wstring(native_prefix) + std::to_wstring(eff.width) + L"x" +
                            std::to_wstring(eff.height);
    } else {
      const wchar_t* up_prefix =
          is_dlss ? L"DLSS " : (is_fsr ? L"FSR " : (is_xess ? L"XeSS " : L"RUBICON-SR "));
      footer_config_text_ = std::wstring(up_prefix) +
                            std::wstring(mode_label(cur.upscaler_mode)) + L": " +
                            std::to_wstring(eff.width) + L"x" + std::to_wstring(eff.height) +
                            L" -> " + std::to_wstring(eff.target_width) + L"x" +
                            std::to_wstring(eff.target_height);
      if (eff.clamped) {
        footer_config_text_ += L" (1x min)";
      }
    }
    auto low_latency_suffix = [&]() -> std::wstring {
      switch (cur.low_latency_mode) {
        case LowLatencyMode::kOn:
          return (gpu_info_.valid && !gpu_info_.IsNvidia()) ? L" | Reflex (NVIDIA GPU)"
                                                            : L" | Reflex On";
        case LowLatencyMode::kOnBoost:
          return (gpu_info_.valid && !gpu_info_.IsNvidia()) ? L" | Reflex (NVIDIA GPU)"
                                                            : L" | Reflex Boost";
        case LowLatencyMode::kAntiLag2:
          return (gpu_info_.valid && !gpu_info_.IsAmd()) ? L" | Anti-Lag 2 (AMD GPU)"
                                                         : L" | Anti-Lag 2";
        case LowLatencyMode::kXell:
          return (gpu_info_.valid && !gpu_info_.IsIntel()) ? L" | XeLL (Intel GPU)"
                                                           : L" | XeLL";
        default:
          return {};
      }
    };
    const bool non_nvidia = gpu_info_.valid && !gpu_info_.IsNvidia();
    if (is_dlss && non_nvidia) {
      footer_config_text_ += L" (Non-NVIDIA: RUBICON-SR fallback)";
    } else {
      footer_config_text_ += low_latency_suffix();
    }
  } else if (IsSsaaMode(cur.aa_mode)) {
    const EffectiveResolution eff = ComputeEffectiveResolution(
        cur.resolution_scale, cur.aa_mode, cur.ssaa_auto_resolved_step);
    auto step_label = [](AaMode mode) -> const wchar_t* {
      switch (mode) {
        case AaMode::kSsaa125x:
          return L"1.25x";
        case AaMode::kSsaa150x:
          return L"1.5x";
        case AaMode::kSsaa200x:
          return L"2x";
        default:
          return L"1.5x";
      }
    };
    if (cur.aa_mode == AaMode::kSsaaAuto) {
      footer_config_text_ = L"SSAA Auto (" + std::wstring(step_label(cur.ssaa_auto_resolved_step)) +
                            L") -> " + std::to_wstring(eff.width) + L"x" +
                            std::to_wstring(eff.height);
      if (eff.clamped) {
        footer_config_text_ += L" (4x max)";
      }
      if (settings_.ssaa_calibrated_step > 0) {
        footer_config_text_ += L" | F6 Calibrated";
      } else if (gpu_info_.valid && !gpu_info_.name.empty()) {
        footer_config_text_ += L" | " + Utf8ToWide(gpu_info_.name);
      }
    } else {
      footer_config_text_ = L"SSAA " + std::wstring(step_label(cur.aa_mode)) + L" -> " +
                            std::to_wstring(eff.width) + L"x" + std::to_wstring(eff.height) +
                            (eff.clamped ? L" (4x max)" : L" (Lanczos2)");
    }
    switch (cur.low_latency_mode) {
      case LowLatencyMode::kOn:
        footer_config_text_ += (gpu_info_.valid && !gpu_info_.IsNvidia())
                                   ? L" | Reflex (NVIDIA GPU)"
                                   : L" | Reflex On";
        break;
      case LowLatencyMode::kOnBoost:
        footer_config_text_ += (gpu_info_.valid && !gpu_info_.IsNvidia())
                                   ? L" | Reflex (NVIDIA GPU)"
                                   : L" | Reflex Boost";
        break;
      case LowLatencyMode::kAntiLag2:
        footer_config_text_ += (gpu_info_.valid && !gpu_info_.IsAmd())
                                   ? L" | Anti-Lag 2 (AMD GPU)"
                                   : L" | Anti-Lag 2";
        break;
      case LowLatencyMode::kXell:
        footer_config_text_ +=
            (gpu_info_.valid && !gpu_info_.IsIntel()) ? L" | XeLL (Intel GPU)" : L" | XeLL";
        break;
      default:
        break;
    }
  } else {
    switch (cur.low_latency_mode) {
      case LowLatencyMode::kOn:
        footer_config_text_ = (gpu_info_.valid && !gpu_info_.IsNvidia())
                                  ? L"Low Latency: NVIDIA Reflex (requires NVIDIA GPU)"
                                  : L"Low Latency: NVIDIA Reflex";
        break;
      case LowLatencyMode::kOnBoost:
        footer_config_text_ = (gpu_info_.valid && !gpu_info_.IsNvidia())
                                  ? L"Low Latency: NVIDIA Reflex + Boost (requires NVIDIA GPU)"
                                  : L"Low Latency: NVIDIA Reflex + Boost";
        break;
      case LowLatencyMode::kAntiLag2:
        footer_config_text_ = (gpu_info_.valid && !gpu_info_.IsAmd())
                                  ? L"Low Latency: AMD Anti-Lag 2 (requires AMD GPU)"
                                  : L"Low Latency: AMD Anti-Lag 2";
        break;
      case LowLatencyMode::kXell:
        footer_config_text_ = (gpu_info_.valid && !gpu_info_.IsIntel())
                                  ? L"Low Latency: Intel XeLL (requires Intel GPU)"
                                  : L"Low Latency: Intel XeLL";
        break;
      default:
        footer_config_text_ =
            L"Config: " + Utf8ToWide(PathToUtf8ForwardSlash(paths_.f6_settings_ini));
        break;
    }
  }
  InvalidateRectLogical(kFooterPillX, kFooterPillY, kFooterPillW, kFooterPillH);
}

void LauncherWindow::RefreshExtractButtonState() {
  if (!btn_extract_) {
    return;
  }
  const bool update_busy = is_checking_update_ || is_fetching_releases_ ||
                           is_downloading_update_ || is_unpacking_update_;
  if (is_extracting_) {
    SetWindowTextW(btn_extract_, L"Cancel Extract");
    EnableWindow(btn_extract_, TRUE);
  } else {
    SetWindowTextW(btn_extract_, L"Extract ISO...");
    const bool can_extract =
        !update_busy && validation_.valid && validation_.IsDiscImage() && rexglue_exe_exists_;
    EnableWindow(btn_extract_, can_extract ? TRUE : FALSE);
  }
  InvalidateRect(btn_extract_, nullptr, FALSE);
}

void LauncherWindow::RefreshInteractiveControlStates() {
  const bool update_busy = is_checking_update_ || is_fetching_releases_ ||
                           is_downloading_update_ || is_unpacking_update_;
  const bool any_busy = is_extracting_ || update_busy || is_game_running_;

  auto set_enabled = [](HWND h, bool enabled) {
    if (h) {
      EnableWindow(h, enabled ? TRUE : FALSE);
      InvalidateRect(h, nullptr, FALSE);
    }
  };

  const bool vendor_upscaler_selected =
      combo_upscaling_ && (GetComboSelection(combo_upscaling_, 0) != 0);
  const bool rubicon_sr_selected =
      !vendor_upscaler_selected && combo_aa_ && (GetComboSelection(combo_aa_, 0) == 2);

  set_enabled(edit_game_path_, !any_busy);
  set_enabled(btn_browse_iso_, !any_busy);
  set_enabled(btn_browse_folder_, !any_busy);
  set_enabled(combo_resolution_, !any_busy);
  set_enabled(combo_upscaling_, !any_busy);
  set_enabled(combo_upscaling_mode_,
              !any_busy && !IsAcvdActive() && (vendor_upscaler_selected || rubicon_sr_selected));
  // Grey out the entire Anti-Aliasing dropdown whenever DLSS, FSR, or XeSS is selected.
  set_enabled(combo_aa_, !any_busy && !vendor_upscaler_selected);
  set_enabled(combo_ao_, !any_busy);
  set_enabled(combo_gi_, !any_busy);
  set_enabled(combo_shadows_, !any_busy);
  set_enabled(combo_reflections_, !any_busy);
  set_enabled(combo_dof_, !any_busy);
  set_enabled(combo_bloom_, !any_busy);
  set_enabled(combo_shading_, !any_busy);
  set_enabled(combo_aniso_, !any_busy);
  set_enabled(combo_low_latency_, !any_busy);
  set_enabled(check_vsync_, !any_busy);
  set_enabled(check_volfog_, !any_busy);
  set_enabled(check_neural_pbr_, !any_busy);
  set_enabled(check_added_pointlights_, !any_busy);
  set_enabled(btn_compile_shaders_, !any_busy);
  set_enabled(btn_bake_pbr_, !any_busy && !IsAcvdActive());
  set_enabled(btn_save_, !any_busy);
  set_enabled(btn_import_save_, !any_busy);
  set_enabled(btn_play_, !any_busy);

  if (btn_revert_version_) {
    if (is_fetching_releases_) {
      SetWindowTextW(btn_revert_version_, L"Loading...");
      EnableWindow(btn_revert_version_, FALSE);
    } else {
      SetWindowTextW(btn_revert_version_, L"Revert Build");
      EnableWindow(btn_revert_version_, any_busy ? FALSE : TRUE);
    }
    InvalidateRect(btn_revert_version_, nullptr, FALSE);
  }

  if (btn_update_) {
    if (is_checking_update_) {
      SetWindowTextW(btn_update_, L"Checking...");
      EnableWindow(btn_update_, FALSE);
    } else if (is_downloading_update_) {
      SetWindowTextW(btn_update_, L"Cancel Update");
      EnableWindow(btn_update_, TRUE);
    } else if (is_unpacking_update_) {
      SetWindowTextW(btn_update_, L"Unpacking...");
      EnableWindow(btn_update_, FALSE);
    } else {
      SetWindowTextW(btn_update_, L"Check Updates");
      EnableWindow(btn_update_, (is_extracting_ || is_fetching_releases_) ? FALSE : TRUE);
    }
    InvalidateRect(btn_update_, nullptr, FALSE);
  }

  RefreshExtractButtonState();
}

void LauncherWindow::SetBusyState(bool busy) {
  is_extracting_ = busy;
  RefreshInteractiveControlStates();
}

void LauncherWindow::SetUpdateFooterStatus(const std::wstring& text,
                                           double progress_fraction,
                                           bool is_success) {
  update_status_override_ = text;
  update_progress_fraction_ = progress_fraction;
  update_status_is_success_ = is_success;
  InvalidateRectLogical(kFooterPillX, kFooterPillY, kFooterPillW, kFooterPillH);
}

void LauncherWindow::SetStatusText(const std::wstring& title,
                                   const std::wstring& detail,
                                   COLORREF dot_color) {
  status_title_ = title;
  status_detail_ = detail;
  status_dot_color_ = dot_color;
  InvalidateCard1Status();
}

void LauncherWindow::InvalidateCard1Status() {
  InvalidateRectLogical(440, kCard1Y + 22, 454, 40);
}

void LauncherWindow::InvalidateShaderCard() {
  InvalidateRectLogical(kRightColX, kShaderCardY, kRightColW, kShaderCardH);
}

void LauncherWindow::RefreshShaderCacheStatus() {
  const LauncherSettings cur = GatherSettingsFromControls();
  shader_status_ = EvaluateShaderCacheStatus(paths_, cur, gpu_info_);

  if (btn_compile_shaders_) {
    if (shader_status_.state == ShaderCacheState::kCompiled) {
      SetWindowTextW(btn_compile_shaders_, L"Shaders Ready");
      std::wstring tip = L"Shaders are compiled and up to date for this GPU & configuration.\n";
      if (gpu_info_.valid && !gpu_info_.name.empty()) {
        tip += L"\u2022 GPU: " + Utf8ToWide(gpu_info_.name) + L"\n";
        if (!gpu_info_.driver_version_str.empty()) {
          tip += L"\u2022 Driver: " + Utf8ToWide(gpu_info_.driver_version_str) + L"\n";
        }
      }
      tip += L"\u2022 Cached: " + FormatWithCommas(shader_status_.compiled_shaders) +
             L" shaders, " + FormatWithCommas(shader_status_.compiled_psos) + L" PSOs (" +
             FormatMegabytes(shader_status_.plib_size_bytes) + L")\n";
      tip += L"Click to force recompile all shaders.";
      compile_tooltip_text_ = tip;
    } else {
      SetWindowTextW(btn_compile_shaders_, L"Compile Shaders");
      std::wstring tip =
          IsAcvdActive()
              ? L"Precompiles all AC:VD Xbox 360 shaders & D3D12 pipelines into your local cache.\n"
              : L"Precompiles all AC:FA shaders & terrain tessellation PSOs into your D3D12 cache.\n";
      if (!shader_status_.reason.empty()) {
        tip += L"\u2022 Status: " + Utf8ToWide(shader_status_.reason);
      }
      compile_tooltip_text_ = tip;
    }
    UpdateControlTooltip(btn_compile_shaders_, compile_tooltip_text_.c_str());
    InvalidateRect(btn_compile_shaders_, nullptr, FALSE);
  }

  InvalidateShaderCard();
}

void LauncherWindow::InvalidateUpdateBanner() {
  InvalidateRectLogical(kUpdateBannerX, kUpdateBannerY, kUpdateBannerW, kUpdateBannerH);
}

void LauncherWindow::InvalidateRectLogical(int x, int y, int w, int h) {
  if (!hwnd_) {
    return;
  }
  RECT r = ScaleRect(x, y, w, h);
  InvalidateRect(hwnd_, &r, FALSE);
}

void LauncherWindow::OnPaint() {
  PAINTSTRUCT ps{};
  HDC hdc = BeginPaint(hwnd_, &ps);
  RECT client{};
  GetClientRect(hwnd_, &client);

  // Double-buffer to keep painting flicker-free.
  HDC mem_dc = CreateCompatibleDC(hdc);
  HBITMAP mem_bmp = CreateCompatibleBitmap(hdc, client.right, client.bottom);
  HGDIOBJ old_bmp = SelectObject(mem_dc, mem_bmp);

  // Blit cached wallpaper + frosted glass panels.
  if (composited_bg_dc_) {
    BitBlt(mem_dc, 0, 0, client.right, client.bottom, composited_bg_dc_, 0, 0, SRCCOPY);
  } else {
    FillRect(mem_dc, &client, bg_brush_);
  }

  SetBkMode(mem_dc, TRANSPARENT);

  if (active_tab_ == GameTab::kAcfa || active_tab_ == GameTab::kAcvd) {
  // --- Dynamic Card 1 Status ---
  DrawFilledCircle(mem_dc, Scale(447), Scale(kCard1Y + 34), Scale(5), status_dot_color_);

  SelectObject(mem_dc, font_body_bold_);
  SetTextColor(mem_dc, kColorText);
  RECT st_title_rc = ScaleRect(460, kCard1Y + 25, 430, 18);
  DrawTextW(mem_dc, status_title_.c_str(), -1, &st_title_rc,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

  SelectObject(mem_dc, font_small_);
  SetTextColor(mem_dc, kColorMuted);
  RECT st_detail_rc = ScaleRect(460, kCard1Y + 43, 430, 16);
  DrawTextW(mem_dc, status_detail_.c_str(), -1, &st_detail_rc,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

  // --- Dynamic Card 3: Shader Cache Status ---
  {
    COLORREF cache_dot = kColorAccent;
    std::wstring cache_title;
    std::wstring cache_detail;
    switch (shader_status_.state) {
      case ShaderCacheState::kCompiled:
        cache_dot = kColorCompiledGreen;
        cache_title = L"Shader Cache: Ready (" + FormatWithCommas(shader_status_.compiled_psos) +
                      L" PSOs)";
        cache_detail = Utf8ToWide(shader_status_.gpu_summary);
        if (shader_status_.plib_size_bytes > 0) {
          if (!cache_detail.empty()) {
            cache_detail += L"  \u2022  ";
          }
          cache_detail += FormatMegabytes(shader_status_.plib_size_bytes);
        }
        break;
      case ShaderCacheState::kNeedsCompile:
        cache_dot = kColorAccent;
        cache_title = L"Shader Cache: Compilation Needed";
        cache_detail = shader_status_.reason.empty()
                           ? L"Click Compile Shaders to precompile."
                           : Utf8ToWide(shader_status_.reason);
        break;
      case ShaderCacheState::kMissingCompiler:
        cache_dot = kColorStatusInvalid;
        cache_title = L"Shader Cache: Compiler Missing";
        cache_detail = shader_status_.reason.empty()
                           ? (std::wstring(ActiveGameCompilerName()) + L" not found.")
                           : Utf8ToWide(shader_status_.reason);
        break;
      case ShaderCacheState::kMissingGameData:
        cache_dot = kColorStatusWarn;
        cache_title = L"Shader Cache: Waiting for Game Data";
        cache_detail = shader_status_.reason.empty()
                           ? (std::wstring(L"Select extracted ") + ActiveGameShortName() +
                              L" game folder.")
                           : Utf8ToWide(shader_status_.reason);
        break;
    }

    DrawFilledCircle(mem_dc, Scale(kRightColX + 18), Scale(kShaderCardY + 23), Scale(5), cache_dot);
    SelectObject(mem_dc, font_body_bold_);
    SetTextColor(mem_dc, shader_status_.state == ShaderCacheState::kCompiled ? kColorCompiledGreen
                                                                             : kColorText);
    RECT sc_t_rc = ScaleRect(kRightColX + 30, kShaderCardY + 6, kRightColW - 252, 17);
    DrawTextW(mem_dc, cache_title.c_str(), -1, &sc_t_rc,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    SelectObject(mem_dc, font_small_);
    SetTextColor(mem_dc, kColorMuted);
    RECT sc_d_rc = ScaleRect(kRightColX + 30, kShaderCardY + 23, kRightColW - 252, 16);
    DrawTextW(mem_dc, cache_detail.c_str(), -1, &sc_d_rc,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
  }

  // --- Dynamic Bottom-Left Engine / Config Pill Text ---
  SelectObject(mem_dc, font_small_);
  SetTextColor(mem_dc, acfa_exe_exists_ ? kColorStatusReady : kColorStatusWarn);
  RECT eng_rc = ScaleRect(kFooterPillX + 12, kFooterPillY + 6, kFooterPillW - 24, 16);
  DrawTextW(mem_dc, footer_engine_text_.c_str(), -1, &eng_rc,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

  const std::wstring& line2 =
      update_status_override_.empty() ? footer_config_text_ : update_status_override_;
  const COLORREF line2_color =
      update_status_override_.empty()
          ? kColorMuted
          : (update_status_is_success_ ? kColorStatusReady : kColorAccent);
  SetTextColor(mem_dc, line2_color);
  RECT cfg_rc = ScaleRect(kFooterPillX + 12, kFooterPillY + 22, kFooterPillW - 24, 16);
  DrawTextW(mem_dc, line2.c_str(), -1, &cfg_rc,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

  if (update_progress_fraction_ >= 0.0) {
    const double clamped = std::max(0.0, std::min(1.0, update_progress_fraction_));
    Gdiplus::Graphics pg(mem_dc);
    pg.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    const Gdiplus::REAL bar_x = static_cast<Gdiplus::REAL>(Scale(kFooterPillX + 10));
    const Gdiplus::REAL bar_y =
        static_cast<Gdiplus::REAL>(Scale(kFooterPillY + kFooterPillH - 5));
    const Gdiplus::REAL bar_w = static_cast<Gdiplus::REAL>(Scale(kFooterPillW - 20));
    const Gdiplus::REAL bar_h = static_cast<Gdiplus::REAL>(std::max(2, Scale(3)));
    FillAndStrokeRoundRect(pg, bar_x, bar_y, bar_w, bar_h, bar_h * 0.5f,
                           Gdiplus::Color(150, 40, 48, 60), Gdiplus::Color(0, 0, 0, 0), 0.0f);
    if (clamped > 0.01) {
      FillAndStrokeRoundRect(pg, bar_x, bar_y,
                             static_cast<Gdiplus::REAL>(bar_w * clamped), bar_h, bar_h * 0.5f,
                             ToGdipColor(kColorAccent, 240), Gdiplus::Color(0, 0, 0, 0), 0.0f);
    }
  }

  // --- Dynamic Bottom-Right Save Data Pill Text ---
  SelectObject(mem_dc, font_small_);
  SetTextColor(mem_dc, has_central_saves_ ? kColorStatusReady : kColorStatusWarn);
  RECT save_l1_rc = ScaleRect(kSavePillX + 12, kSavePillY + 6, kSavePillW - 154, 16);
  DrawTextW(mem_dc, save_status_line1_.c_str(), -1, &save_l1_rc,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

  SetTextColor(mem_dc, kColorMuted);
  RECT save_l2_rc = ScaleRect(kSavePillX + 12, kSavePillY + 22, kSavePillW - 154, 16);
  DrawTextW(mem_dc, save_status_line2_.c_str(), -1, &save_l2_rc,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

  // --- Red Alert Banner Above "Check for Updates" ---
  if (has_new_version_available_) {
    SelectObject(mem_dc, font_subtitle_);
    RECT alert_rc =
        ScaleRect(kUpdateBannerX, kUpdateBannerY, kUpdateBannerW, kUpdateBannerH);
    RECT shadow_rc{alert_rc.left + 1, alert_rc.top + 1, alert_rc.right + 1, alert_rc.bottom + 1};
    SetTextColor(mem_dc, RGB(0x0B, 0x0E, 0x13));
    DrawTextW(mem_dc, L"There is a new version!", -1, &shadow_rc,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SetTextColor(mem_dc, kColorUpdateAlert);
    DrawTextW(mem_dc, L"There is a new version!", -1, &alert_rc,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  }
  }  // active_tab_ == GameTab::kAcfa || active_tab_ == GameTab::kAcvd

  BitBlt(hdc, 0, 0, client.right, client.bottom, mem_dc, 0, 0, SRCCOPY);
  SelectObject(mem_dc, old_bmp);
  DeleteObject(mem_bmp);
  DeleteDC(mem_dc);
  EndPaint(hwnd_, &ps);
}

void LauncherWindow::DrawTabButton(const DRAWITEMSTRUCT* dis, GameTab tab) {
  HDC hdc = dis->hDC;
  RECT rc = dis->rcItem;
  const int w = rc.right - rc.left;
  const int h = rc.bottom - rc.top;
  const size_t idx = static_cast<size_t>(tab);
  const bool enabled = IsTabEnabled(tab) && ((dis->itemState & ODS_DISABLED) == 0);
  const bool active = enabled && (active_tab_ == tab);
  const bool hovered = enabled && (dis->hwndItem == hovered_button_);
  const bool pressed = enabled && ((dis->itemState & ODS_SELECTED) != 0);

  if (composited_bg_dc_) {
    RECT parent_rc = rc;
    MapWindowPoints(dis->hwndItem, hwnd_, reinterpret_cast<POINT*>(&parent_rc), 2);
    BitBlt(hdc, rc.left, rc.top, w, h, composited_bg_dc_, parent_rc.left, parent_rc.top, SRCCOPY);
  } else {
    FillRect(hdc, &rc, bg_brush_);
  }

  Gdiplus::Graphics g(hdc);
  g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
  g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
  g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
  g.SetCompositingQuality(Gdiplus::CompositingQualityHighQuality);

  const Gdiplus::REAL rx = static_cast<Gdiplus::REAL>(rc.left) + 0.5f;
  const Gdiplus::REAL ry = static_cast<Gdiplus::REAL>(rc.top) + 0.5f;
  const Gdiplus::REAL rw = static_cast<Gdiplus::REAL>(w) - 1.0f;
  const Gdiplus::REAL rh = static_cast<Gdiplus::REAL>(h) - 1.0f;
  const Gdiplus::REAL radius = static_cast<Gdiplus::REAL>(Scale(6));

  Gdiplus::GraphicsPath tab_path;
  BuildTopRoundedRectPath(tab_path, rx, ry, rw, rh, radius);

  if (active) {
    Gdiplus::LinearGradientBrush fill_brush(
        Gdiplus::PointF(0.0f, ry), Gdiplus::PointF(0.0f, ry + rh),
        Gdiplus::Color(255, 34, 42, 55), Gdiplus::Color(255, 19, 24, 33));
    fill_brush.SetWrapMode(Gdiplus::WrapModeTileFlipXY);
    g.FillPath(&fill_brush, &tab_path);

    // Subtle warm amber glow rising gently from the active bottom accent bar (full-height gradient, no tiling).
    Gdiplus::LinearGradientBrush sheen(
        Gdiplus::PointF(0.0f, ry), Gdiplus::PointF(0.0f, ry + rh),
        Gdiplus::Color(0, 224, 138, 46), Gdiplus::Color(44, 224, 138, 46));
    sheen.SetWrapMode(Gdiplus::WrapModeTileFlipXY);
    const Gdiplus::Color sheen_colors[3] = {
        Gdiplus::Color(0, 224, 138, 46),
        Gdiplus::Color(6, 224, 138, 46),
        Gdiplus::Color(46, 224, 138, 46),
    };
    const Gdiplus::REAL sheen_pos[3] = {0.0f, 0.55f, 1.0f};
    sheen.SetInterpolationColors(sheen_colors, sheen_pos, 3);
    g.FillPath(&sheen, &tab_path);

    Gdiplus::Pen border_pen(Gdiplus::Color(220, 108, 124, 148), 1.0f);
    g.DrawPath(&border_pen, &tab_path);

    // Iconic Armored Core amber active indicator bar along the bottom edge.
    const int bar_h = std::max(2, Scale(3));
    Gdiplus::SolidBrush accent_brush(ToGdipColor(kColorAccent, 255));
    g.FillRectangle(&accent_brush, static_cast<Gdiplus::REAL>(rc.left + 1),
                    static_cast<Gdiplus::REAL>(rc.bottom - bar_h),
                    static_cast<Gdiplus::REAL>(w - 2), static_cast<Gdiplus::REAL>(bar_h));
  } else if (enabled) {
    const Gdiplus::Color fill_col =
        pressed ? Gdiplus::Color(240, 20, 26, 35)
                : (hovered ? Gdiplus::Color(235, 25, 32, 43) : Gdiplus::Color(215, 17, 21, 29));
    Gdiplus::SolidBrush fill_brush(fill_col);
    g.FillPath(&fill_brush, &tab_path);

    const Gdiplus::Color border_col =
        hovered ? Gdiplus::Color(180, 92, 108, 132) : Gdiplus::Color(110, 56, 68, 86);
    Gdiplus::Pen border_pen(border_col, 1.0f);
    g.DrawPath(&border_pen, &tab_path);
  } else {
    // Greyed-out / disabled future recomp tab.
    Gdiplus::SolidBrush fill_brush(Gdiplus::Color(225, 13, 16, 22));
    g.FillPath(&fill_brush, &tab_path);

    Gdiplus::Pen border_pen(Gdiplus::Color(80, 50, 58, 72), 1.0f);
    g.DrawPath(&border_pen, &tab_path);
  }

  // Draw official game logo centered inside the tab (or crisp text fallback if missing).
  Gdiplus::Bitmap* logo = (idx < kGameTabCount) ? tab_logos_[idx] : nullptr;
  const int bottom_reserve = active ? Scale(3) : 0;
  const int pad_x = Scale(12);
  const int pad_y = Scale(5);
  const int avail_w = std::max(1, w - 2 * pad_x);
  const int avail_h = std::max(1, h - bottom_reserve - 2 * pad_y);

  if (logo && logo->GetWidth() > 0 && logo->GetHeight() > 0) {
    const double logo_w = static_cast<double>(logo->GetWidth());
    const double logo_h = static_cast<double>(logo->GetHeight());
    const double fit_scale = std::min(static_cast<double>(avail_w) / logo_w,
                                      static_cast<double>(avail_h) / logo_h);
    const Gdiplus::REAL dst_w = static_cast<Gdiplus::REAL>(logo_w * fit_scale);
    const Gdiplus::REAL dst_h = static_cast<Gdiplus::REAL>(logo_h * fit_scale);
    const Gdiplus::REAL dst_x =
        static_cast<Gdiplus::REAL>(rc.left) + (static_cast<Gdiplus::REAL>(w) - dst_w) * 0.5f;
    const Gdiplus::REAL dst_y =
        static_cast<Gdiplus::REAL>(rc.top) +
        (static_cast<Gdiplus::REAL>(h - bottom_reserve) - dst_h) * 0.5f;

    if (active) {
      g.DrawImage(logo, Gdiplus::RectF(dst_x, dst_y, dst_w, dst_h));
    } else if (enabled) {
      const Gdiplus::REAL alpha = hovered ? 0.96f : 0.80f;
      Gdiplus::ColorMatrix cm = {{
          {1.0f, 0.0f, 0.0f, 0.0f, 0.0f},
          {0.0f, 1.0f, 0.0f, 0.0f, 0.0f},
          {0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
          {0.0f, 0.0f, 0.0f, alpha, 0.0f},
          {0.0f, 0.0f, 0.0f, 0.0f, 1.0f},
      }};
      Gdiplus::ImageAttributes ia;
      ia.SetColorMatrix(&cm);
      g.DrawImage(logo, Gdiplus::RectF(dst_x, dst_y, dst_w, dst_h), 0.0f, 0.0f,
                  static_cast<Gdiplus::REAL>(logo->GetWidth()),
                  static_cast<Gdiplus::REAL>(logo->GetHeight()), Gdiplus::UnitPixel, &ia);
    } else {
      // Desaturated monochrome + dimmed alpha so greyed-out tabs remain crisp & recognizable.
      Gdiplus::ColorMatrix cm = {{
          {0.38f, 0.38f, 0.38f, 0.0f, 0.0f},
          {0.38f, 0.38f, 0.38f, 0.0f, 0.0f},
          {0.14f, 0.14f, 0.14f, 0.0f, 0.0f},
          {0.0f, 0.0f, 0.0f, 0.30f, 0.0f},
          {0.0f, 0.0f, 0.0f, 0.0f, 1.0f},
      }};
      Gdiplus::ImageAttributes ia;
      ia.SetColorMatrix(&cm);
      g.DrawImage(logo, Gdiplus::RectF(dst_x, dst_y, dst_w, dst_h), 0.0f, 0.0f,
                  static_cast<Gdiplus::REAL>(logo->GetWidth()),
                  static_cast<Gdiplus::REAL>(logo->GetHeight()), Gdiplus::UnitPixel, &ia);
    }
  } else if (idx < kGameTabCount) {
    RECT text_rc{rc.left + pad_x, rc.top, rc.right - pad_x, rc.bottom - bottom_reserve};
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, active ? kColorText : (enabled ? kColorMuted : kColorDisabledText));
    HGDIOBJ old_font = SelectObject(hdc, font_section_);
    DrawTextW(hdc, kGameTabs[idx].fallback_label, -1, &text_rc,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(hdc, old_font);
  }
}

void LauncherWindow::OnDrawItem(const DRAWITEMSTRUCT* dis) {
  if (!dis) {
    return;
  }

  if (dis->CtlType == ODT_BUTTON) {
    switch (dis->CtlID) {
      case kIdTabAc4:
        DrawTabButton(dis, GameTab::kAc4);
        return;
      case kIdTabAcfa:
        DrawTabButton(dis, GameTab::kAcfa);
        return;
      case kIdTabAcv:
        DrawTabButton(dis, GameTab::kAcv);
        return;
      case kIdTabAcvd:
        DrawTabButton(dis, GameTab::kAcvd);
        return;
      default:
        break;
    }
  }

  if (dis->CtlType == ODT_COMBOBOX && dis->CtlID == kIdComboLowLatency) {
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;
    const int idx = static_cast<int>(dis->itemID);
    const bool in_edit = (dis->itemState & ODS_COMBOBOXEDIT) != 0;
    const bool ctrl_disabled = (dis->itemState & ODS_DISABLED) != 0;
    const bool item_enabled =
        (idx >= 0) && !ctrl_disabled && IsLowLatencyItemEnabled(idx);
    const bool selected = (dis->itemState & ODS_SELECTED) != 0 && !in_edit && item_enabled;

    if (in_edit) {
      bool themed_bg = false;
      if (HTHEME theme = OpenThemeData(dis->hwndItem, L"DarkMode_CFD::Combobox")) {
        RECT bg_rc = rc;
        InflateRect(&bg_rc, Scale(2), Scale(2));
        if (SUCCEEDED(DrawThemeBackground(theme, hdc, CP_READONLY,
                                          ctrl_disabled ? CBRO_DISABLED : CBRO_NORMAL, &bg_rc,
                                          &rc))) {
          themed_bg = true;
        }
        CloseThemeData(theme);
      }
      if (!themed_bg) {
        HBRUSH b = CreateSolidBrush(ctrl_disabled ? kColorDisabledBg : RGB(0x28, 0x2C, 0x34));
        FillRect(hdc, &rc, b);
        DeleteObject(b);
      }
    } else if (selected) {
      HBRUSH sel_b = CreateSolidBrush(RGB(0x2D, 0x3B, 0x4E));
      FillRect(hdc, &rc, sel_b);
      DeleteObject(sel_b);
    } else {
      FillRect(hdc, &rc, edit_brush_);
    }

    if (idx >= 0) {
      const LRESULT text_len = SendMessageW(dis->hwndItem, CB_GETLBTEXTLEN, idx, 0);
      if (text_len > 0 && text_len != CB_ERR) {
        std::wstring text(static_cast<std::size_t>(text_len) + 1, L'\0');
        SendMessageW(dis->hwndItem, CB_GETLBTEXT, idx, reinterpret_cast<LPARAM>(text.data()));
        text.resize(static_cast<std::size_t>(text_len));

        RECT text_rc = rc;
        text_rc.left += Scale(4);
        text_rc.right -= Scale(4);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, item_enabled ? kColorText : kColorDisabledText);
        HGDIOBJ old_font = SelectObject(hdc, font_body_);
        DrawTextW(hdc, text.c_str(), -1, &text_rc,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(hdc, old_font);
      }
    }
    return;
  }

  if (dis->CtlType != ODT_BUTTON) {
    return;
  }

  const bool is_disabled = (dis->itemState & ODS_DISABLED) != 0;
  const bool is_pressed = (dis->itemState & ODS_SELECTED) != 0;
  const bool is_hovered = (!is_disabled && dis->hwndItem == hovered_button_);

  HDC hdc = dis->hDC;
  RECT rc = dis->rcItem;
  const int w = rc.right - rc.left;
  const int h = rc.bottom - rc.top;

  // Blit the exact underlying slice of the cached composited background
  // so rounded corners blend seamlessly into the frosted glass & wallpaper.
  if (composited_bg_dc_) {
    RECT parent_rc = rc;
    MapWindowPoints(dis->hwndItem, hwnd_, reinterpret_cast<POINT*>(&parent_rc), 2);
    BitBlt(hdc, rc.left, rc.top, w, h, composited_bg_dc_, parent_rc.left, parent_rc.top, SRCCOPY);
  } else {
    FillRect(hdc, &rc, card_brush_);
  }

  Gdiplus::Graphics g(hdc);
  g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

  // Custom dark-mode checkbox toggles.
  if (dis->CtlID == kIdCheckVsync || dis->CtlID == kIdCheckVolfog ||
      dis->CtlID == kIdCheckNeuralPbr || dis->CtlID == kIdCheckAddedPointlights) {
    bool is_checked = false;
    if (dis->CtlID == kIdCheckVsync) {
      is_checked = vsync_checked_;
    } else if (dis->CtlID == kIdCheckVolfog) {
      is_checked = volfog_checked_;
    } else if (dis->CtlID == kIdCheckNeuralPbr) {
      is_checked = neural_pbr_checked_;
    } else {
      is_checked = added_pointlights_checked_;
    }

    const Gdiplus::REAL box_sz = static_cast<Gdiplus::REAL>(Scale(16));
    const Gdiplus::REAL box_y =
        static_cast<Gdiplus::REAL>(rc.top) + (static_cast<Gdiplus::REAL>(h) - box_sz) * 0.5f;
    const Gdiplus::REAL box_x = static_cast<Gdiplus::REAL>(rc.left);

    Gdiplus::Color box_fill = ToGdipColor(kColorEditBg, 235);
    Gdiplus::Color box_border =
        is_hovered ? Gdiplus::Color(255, 0x62, 0x72, 0x89) : ToGdipColor(kColorSecondaryBorder, 220);
    if (is_disabled) {
      box_fill = ToGdipColor(kColorDisabledBg, 190);
      box_border = ToGdipColor(kColorDisabledBorder, 190);
    } else if (is_checked) {
      const COLORREF c =
          is_pressed ? kColorAccentPressed : (is_hovered ? kColorAccentHover : kColorAccent);
      box_fill = ToGdipColor(c, 255);
      box_border = box_fill;
    }

    FillAndStrokeRoundRect(g, box_x, box_y, box_sz, box_sz, static_cast<Gdiplus::REAL>(Scale(4)),
                           box_fill, box_border, 1.0f);

    if (is_checked) {
      const Gdiplus::Color chk_color =
          is_disabled ? ToGdipColor(kColorDisabledText, 255) : Gdiplus::Color(255, 16, 19, 24);
      Gdiplus::Pen chk_pen(chk_color, static_cast<Gdiplus::REAL>(std::max(1, Scale(2))));
      chk_pen.SetStartCap(Gdiplus::LineCapRound);
      chk_pen.SetEndCap(Gdiplus::LineCapRound);
      chk_pen.SetLineJoin(Gdiplus::LineJoinRound);
      Gdiplus::PointF pts[3] = {
          {box_x + static_cast<Gdiplus::REAL>(Scale(4)), box_y + static_cast<Gdiplus::REAL>(Scale(8))},
          {box_x + static_cast<Gdiplus::REAL>(Scale(7)), box_y + static_cast<Gdiplus::REAL>(Scale(11))},
          {box_x + static_cast<Gdiplus::REAL>(Scale(12)), box_y + static_cast<Gdiplus::REAL>(Scale(5))},
      };
      g.DrawLines(&chk_pen, pts, 3);
    }

    std::wstring label = GetControlText(dis->hwndItem);
    RECT text_rc{static_cast<LONG>(box_x + box_sz) + Scale(8), rc.top, rc.right, rc.bottom};
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, is_disabled ? kColorDisabledText : kColorText);
    HGDIOBJ old_font = SelectObject(hdc, font_body_);
    DrawTextW(hdc, label.c_str(), -1, &text_rc,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(hdc, old_font);
    return;
  }

  // --- Owner-Drawn Compile Shaders / Shaders Compiled Button ---
  if (dis->CtlID == kIdBtnCompileShaders) {
    const bool is_compiled = (shader_status_.state == ShaderCacheState::kCompiled);
    Gdiplus::Color fill;
    Gdiplus::Color border;
    COLORREF text_color = kColorText;

    if (is_disabled) {
      fill = ToGdipColor(kColorDisabledBg, 185);
      border = ToGdipColor(kColorDisabledBorder, 175);
      text_color = kColorDisabledText;
    } else if (is_compiled) {
      const COLORREF c = is_pressed ? kColorCompiledPressed
                                    : (is_hovered ? kColorCompiledHover : kColorCompiledBg);
      fill = ToGdipColor(c, 240);
      border = is_hovered ? ToGdipColor(kColorCompiledGreen, 255)
                          : Gdiplus::Color(215, 0x2E, 0xA8, 0x62);
      text_color = kColorCompiledText;
    } else {
      const COLORREF c = is_pressed ? kColorAmberSubtlePressed
                                    : (is_hovered ? kColorAmberSubtleHover : kColorAmberSubtleBg);
      fill = ToGdipColor(c, 245);
      border = is_hovered ? ToGdipColor(kColorAccentHover, 255) : ToGdipColor(kColorAccent, 235);
      text_color = kColorAmberText;
    }

    FillAndStrokeRoundRect(g, static_cast<Gdiplus::REAL>(rc.left),
                           static_cast<Gdiplus::REAL>(rc.top), static_cast<Gdiplus::REAL>(w),
                           static_cast<Gdiplus::REAL>(h), static_cast<Gdiplus::REAL>(Scale(7)),
                           fill, border, is_compiled || !is_disabled ? 1.25f : 1.0f);

    const std::wstring label = GetControlText(dis->hwndItem);
    SIZE text_sz{};
    HGDIOBJ old_font = SelectObject(hdc, font_button_);
    GetTextExtentPoint32W(hdc, label.c_str(), static_cast<int>(label.size()), &text_sz);

    if (is_compiled) {
      const int icon_sz = Scale(16);
      const int gap = Scale(7);
      const int total_w = text_sz.cx + gap + icon_sz;
      const int start_x = rc.left + (std::max)(Scale(8), (w - total_w) / 2);

      RECT text_rc{start_x, rc.top, start_x + text_sz.cx + Scale(2), rc.bottom};
      SetBkMode(hdc, TRANSPARENT);
      SetTextColor(hdc, text_color);
      DrawTextW(hdc, label.c_str(), -1, &text_rc,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

      const Gdiplus::REAL icon_x = static_cast<Gdiplus::REAL>(start_x + text_sz.cx + gap);
      const Gdiplus::REAL icon_y =
          static_cast<Gdiplus::REAL>(rc.top) + static_cast<Gdiplus::REAL>(h - icon_sz) * 0.5f;
      DrawGreenCheckmarkBadge(g, icon_x, icon_y, static_cast<Gdiplus::REAL>(icon_sz), is_disabled);
    } else {
      const int icon_sz = Scale(13);
      const int gap = Scale(7);
      const int total_w = icon_sz + gap + text_sz.cx;
      const int start_x = rc.left + (std::max)(Scale(8), (w - total_w) / 2);

      const Gdiplus::REAL icon_x = static_cast<Gdiplus::REAL>(start_x);
      const Gdiplus::REAL icon_y =
          static_cast<Gdiplus::REAL>(rc.top) + static_cast<Gdiplus::REAL>(h - icon_sz) * 0.5f;
      const Gdiplus::Color spark_col =
          is_disabled ? ToGdipColor(kColorDisabledText, 255)
                      : (is_hovered ? ToGdipColor(kColorAccentHover, 255)
                                    : ToGdipColor(kColorAccent, 255));
      DrawAmberSparkIcon(g, icon_x, icon_y, static_cast<Gdiplus::REAL>(icon_sz), spark_col);

      RECT text_rc{start_x + icon_sz + gap, rc.top, rc.right - Scale(6), rc.bottom};
      SetBkMode(hdc, TRANSPARENT);
      SetTextColor(hdc, text_color);
      DrawTextW(hdc, label.c_str(), -1, &text_rc,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    SelectObject(hdc, old_font);
    return;
  }

  const bool is_play = (dis->CtlID == kIdBtnPlay);

  Gdiplus::Color fill = ToGdipColor(kColorSecondary, 215);
  Gdiplus::Color border = ToGdipColor(kColorSecondaryBorder, 200);
  COLORREF text_color = kColorText;

  if (is_disabled) {
    fill = ToGdipColor(kColorDisabledBg, 175);
    border = ToGdipColor(kColorDisabledBorder, 165);
    text_color = kColorDisabledText;
  } else if (is_play) {
    const COLORREF c =
        is_pressed ? kColorAccentPressed : (is_hovered ? kColorAccentHover : kColorAccent);
    fill = ToGdipColor(c, 245);
    border = Gdiplus::Color(255, GetRValue(c), GetGValue(c), GetBValue(c));
    text_color = RGB(0x10, 0x13, 0x18);
  } else {
    const COLORREF c =
        is_pressed ? kColorSecondaryPressed : (is_hovered ? kColorSecondaryHover : kColorSecondary);
    fill = ToGdipColor(c, is_hovered ? 235 : 210);
    border = is_hovered ? Gdiplus::Color(235, 0x5A, 0x6A, 0x80) : ToGdipColor(kColorSecondaryBorder, 200);
    text_color = kColorText;
  }

  FillAndStrokeRoundRect(g, static_cast<Gdiplus::REAL>(rc.left), static_cast<Gdiplus::REAL>(rc.top),
                         static_cast<Gdiplus::REAL>(w), static_cast<Gdiplus::REAL>(h),
                         static_cast<Gdiplus::REAL>(Scale(7)), fill, border, 1.0f);

  std::wstring label = GetControlText(dis->hwndItem);
  const bool is_patreon = (dis->CtlID == kIdBtnPatreon);
  const bool is_kofi = (dis->CtlID == kIdBtnKofi);
  if (is_patreon || is_kofi) {
    SIZE text_sz{};
    HGDIOBJ old_font = SelectObject(hdc, font_button_);
    GetTextExtentPoint32W(hdc, label.c_str(), static_cast<int>(label.size()), &text_sz);
    SelectObject(hdc, old_font);

    const int icon_w = Scale(is_patreon ? 15 : 19);
    const int icon_h = Scale(is_patreon ? 15 : 14);
    const int gap = Scale(7);
    const int total_w = icon_w + gap + text_sz.cx;
    const int start_x = rc.left + std::max(Scale(6), (w - total_w) / 2);
    const Gdiplus::REAL icon_x = static_cast<Gdiplus::REAL>(start_x);
    const Gdiplus::REAL icon_y =
        static_cast<Gdiplus::REAL>(rc.top) + (static_cast<Gdiplus::REAL>(h - icon_h)) * 0.5f;

    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
    if (is_patreon) {
      const Gdiplus::Color patreon_color =
          is_disabled ? ToGdipColor(kColorDisabledText, 255)
                      : (is_hovered ? Gdiplus::Color(255, 0xFF, 0x57, 0x61)
                                    : Gdiplus::Color(255, 0xFF, 0x42, 0x4D));
      DrawPatreonLogo(g, icon_x, icon_y, static_cast<Gdiplus::REAL>(icon_w), patreon_color);
    } else {
      const Gdiplus::Color cup_color =
          is_disabled ? ToGdipColor(kColorDisabledText, 255)
                      : Gdiplus::Color(255, 0xFF, 0xFF, 0xFF);
      const Gdiplus::Color heart_color =
          is_disabled ? ToGdipColor(kColorDisabledText, 255)
                      : (is_hovered ? Gdiplus::Color(255, 0xFF, 0x70, 0x6D)
                                    : Gdiplus::Color(255, 0xFF, 0x5E, 0x5B));
      DrawKofiLogo(g, icon_x, icon_y, static_cast<Gdiplus::REAL>(icon_w),
                   static_cast<Gdiplus::REAL>(icon_h), cup_color, heart_color);
    }

    RECT text_rc{start_x + icon_w + gap, rc.top, rc.right - Scale(4), rc.bottom};
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, text_color);
    old_font = SelectObject(hdc, font_button_);
    DrawTextW(hdc, label.c_str(), -1, &text_rc,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(hdc, old_font);
    return;
  }

  SetBkMode(hdc, TRANSPARENT);
  SetTextColor(hdc, text_color);
  HGDIOBJ old_font = SelectObject(hdc, is_play ? font_play_ : font_button_);
  DrawTextW(hdc, label.c_str(), -1, &rc,
            DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
  SelectObject(hdc, old_font);
}

HBRUSH LauncherWindow::OnCtlColor(HDC hdc, HWND ctrl, UINT msg) {
  (void)ctrl;
  SetBkMode(hdc, TRANSPARENT);
  if (msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX) {
    SetTextColor(hdc, kColorText);
    SetBkColor(hdc, kColorEditBg);
    return edit_brush_;
  }
  SetTextColor(hdc, kColorText);
  SetBkColor(hdc, kColorCardBg);
  return card_brush_;
}

void LauncherWindow::OnCommand(WORD control_id, WORD notify_code) {
  if (control_id == kIdEditGamePath && notify_code == EN_CHANGE && !updating_path_text_) {
    RefreshValidation();
    RefreshShaderCacheStatus();
    return;
  }
  if (control_id == kIdComboUpscaling && notify_code == CBN_SELCHANGE) {
    SyncUpscalingModeLabels();
    RefreshInteractiveControlStates();
    UpdateFooterSummary();
    RefreshShaderCacheStatus();
    return;
  }
  if (control_id == kIdComboLowLatency && notify_code == CBN_SELCHANGE) {
    const int sel = GetComboSelection(combo_low_latency_, 0);
    if (!IsLowLatencyItemEnabled(sel)) {
      int fallback = last_valid_low_latency_idx_;
      const int step = (sel > last_valid_low_latency_idx_) ? 1 : -1;
      for (int probe = sel + step; probe >= 0 && probe <= 4; probe += step) {
        if (IsLowLatencyItemEnabled(probe)) {
          fallback = probe;
          break;
        }
      }
      if (!IsLowLatencyItemEnabled(fallback)) {
        fallback = 0;
      }
      last_valid_low_latency_idx_ = fallback;
      SetComboSelection(combo_low_latency_, fallback);
    } else {
      last_valid_low_latency_idx_ = sel;
    }
    UpdateFooterSummary();
    return;
  }
  if ((control_id == kIdComboResolution || control_id == kIdComboUpscalingMode ||
       control_id == kIdComboAa) &&
      notify_code == CBN_SELCHANGE) {
    if (control_id == kIdComboAa) {
      SyncUpscalingModeLabels();
      RefreshInteractiveControlStates();
    }
    UpdateFooterSummary();
    RefreshShaderCacheStatus();
    return;
  }
  if (notify_code != BN_CLICKED) {
    return;
  }

  switch (control_id) {
    case kIdTabAc4:
      SetActiveTab(GameTab::kAc4);
      break;
    case kIdTabAcfa:
      SetActiveTab(GameTab::kAcfa);
      break;
    case kIdTabAcv:
      SetActiveTab(GameTab::kAcv);
      break;
    case kIdTabAcvd:
      SetActiveTab(GameTab::kAcvd);
      break;
    case kIdBtnBrowseIso:
      OnBrowseIso();
      break;
    case kIdBtnBrowseFolder:
      OnBrowseFolder();
      break;
    case kIdBtnExtract:
      OnExtractOrCancel();
      break;
    case kIdCheckVsync:
      vsync_checked_ = !vsync_checked_;
      InvalidateRect(check_vsync_, nullptr, FALSE);
      break;
    case kIdCheckVolfog:
      volfog_checked_ = !volfog_checked_;
      InvalidateRect(check_volfog_, nullptr, FALSE);
      break;
    case kIdCheckNeuralPbr:
      neural_pbr_checked_ = !neural_pbr_checked_;
      InvalidateRect(check_neural_pbr_, nullptr, FALSE);
      break;
    case kIdCheckAddedPointlights:
      added_pointlights_checked_ = !added_pointlights_checked_;
      InvalidateRect(check_added_pointlights_, nullptr, FALSE);
      break;
    case kIdBtnCompileShaders:
      OnCompileShaders(/*from_play_prompt=*/false);
      break;
    case kIdBtnBakePbr:
      OnBakeNeuralPbr();
      break;
    case kIdBtnUpdate:
      OnCheckOrCancelUpdate();
      break;
    case kIdBtnRevertVersion:
      OnRevertVersion();
      break;
    case kIdBtnSave:
      OnSaveConfig();
      break;
    case kIdBtnImportSave:
      OnImportSave();
      break;
    case kIdBtnReportBug:
      OnReportBug();
      break;
    case kIdBtnPatreon:
      OnOpenPatreon();
      break;
    case kIdBtnKofi:
      OnOpenKofi();
      break;
    case kIdBtnPlay:
      OnPlay();
      break;
    default:
      break;
  }
}

std::wstring LauncherWindow::PickFileIso() {
  IFileOpenDialog* dialog = nullptr;
  HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dialog));
  if (FAILED(hr) || !dialog) {
    return {};
  }

  DWORD options = 0;
  if (SUCCEEDED(dialog->GetOptions(&options))) {
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
  }
  const std::wstring iso_title =
      std::wstring(L"Select ") + ActiveGameDisplayName() + L" ISO or XISO";
  dialog->SetTitle(iso_title.c_str());

  const COMDLG_FILTERSPEC filters[] = {
      {L"Xbox 360 Disc Images (*.iso; *.xiso)", L"*.iso;*.xiso"},
      {L"All Files (*.*)", L"*.*"},
  };
  dialog->SetFileTypes(2, filters);
  dialog->SetFileTypeIndex(1);

  std::wstring result;
  if (SUCCEEDED(dialog->Show(hwnd_))) {
    IShellItem* item = nullptr;
    if (SUCCEEDED(dialog->GetResult(&item)) && item) {
      PWSTR path = nullptr;
      if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
        result = path;
        CoTaskMemFree(path);
      }
      item->Release();
    }
  }
  dialog->Release();
  return result;
}

std::wstring LauncherWindow::PickFolder(const std::filesystem::path& initial_dir,
                                        const wchar_t* title) {
  IFileOpenDialog* dialog = nullptr;
  HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dialog));
  if (FAILED(hr) || !dialog) {
    return {};
  }

  DWORD options = 0;
  if (SUCCEEDED(dialog->GetOptions(&options))) {
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
  }
  dialog->SetTitle(title);

  if (!initial_dir.empty()) {
    IShellItem* init_item = nullptr;
    const std::wstring init_w = initial_dir.wstring();
    if (SUCCEEDED(SHCreateItemFromParsingName(init_w.c_str(), nullptr, IID_PPV_ARGS(&init_item))) &&
        init_item) {
      dialog->SetFolder(init_item);
      init_item->Release();
    }
  }

  std::wstring result;
  if (SUCCEEDED(dialog->Show(hwnd_))) {
    IShellItem* item = nullptr;
    if (SUCCEEDED(dialog->GetResult(&item)) && item) {
      PWSTR path = nullptr;
      if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
        result = path;
        CoTaskMemFree(path);
      }
      item->Release();
    }
  }
  dialog->Release();
  return result;
}

void LauncherWindow::OnBrowseIso() {
  const std::wstring picked = PickFileIso();
  if (picked.empty()) {
    return;
  }
  const std::string normalized = PathToUtf8ForwardSlash(std::filesystem::path(picked));
  updating_path_text_ = true;
  SetWindowTextW(edit_game_path_, Utf8ToWide(normalized).c_str());
  updating_path_text_ = false;
  RefreshValidation();
  RefreshShaderCacheStatus();
}

void LauncherWindow::OnBrowseFolder() {
  const std::wstring current = GetControlText(edit_game_path_);
  std::filesystem::path init_dir;
  if (!current.empty()) {
    std::error_code ec;
    const std::filesystem::path p(current);
    if (std::filesystem::is_directory(p, ec)) {
      init_dir = p;
    } else if (std::filesystem::is_directory(p.parent_path(), ec)) {
      init_dir = p.parent_path();
    }
  }
  const std::wstring folder_title =
      std::wstring(L"Select Extracted ") + ActiveGameShortName() + L" Game Folder";
  const std::wstring picked = PickFolder(init_dir, folder_title.c_str());
  if (picked.empty()) {
    return;
  }
  const std::string normalized = PathToUtf8ForwardSlash(std::filesystem::path(picked));
  updating_path_text_ = true;
  SetWindowTextW(edit_game_path_, Utf8ToWide(normalized).c_str());
  updating_path_text_ = false;
  RefreshValidation();
  RefreshShaderCacheStatus();
}

void LauncherWindow::OnExtractOrCancel() {
  if (is_extracting_) {
    extractor_.Cancel();
    SetStatusText(L"Cancelling Extraction...", L"Waiting for rexglue.exe to stop.",
                  kColorStatusWarn);
    return;
  }

  if (!validation_.valid || !validation_.IsDiscImage()) {
    MessageBoxW(hwnd_, L"Select a valid ISO or XISO disc image before extracting.",
                L"Cannot Extract", MB_OK | MB_ICONWARNING);
    return;
  }
  if (!rexglue_exe_exists_) {
    MessageBoxW(hwnd_, L"rexglue.exe was not found. Direct ISO mounting is still available.",
                L"Extractor Unavailable", MB_OK | MB_ICONERROR);
    return;
  }

  const std::filesystem::path default_dest = DefaultExtractDestination(paths_);
  std::filesystem::path init_dir = default_dest;
  std::error_code ec;
  if (!std::filesystem::exists(init_dir, ec)) {
    init_dir = default_dest.parent_path();
  }

  const std::wstring picked = PickFolder(init_dir, L"Choose Destination Folder for Extraction");
  if (picked.empty()) {
    return;
  }

  pending_extract_dest_ = std::filesystem::path(picked);
  const std::filesystem::path source_image = PathFromUtf8(WideToUtf8(GetControlText(edit_game_path_)));

  SetBusyState(true);
  SetStatusText(L"Extracting Disc Image...", L"Starting rexglue.exe...", kColorStatusWarn);

  HWND target_hwnd = hwnd_;
  const bool started = extractor_.Start(
      paths_.rexglue_exe, source_image, pending_extract_dest_,
      [target_hwnd](const std::string& line) {
        auto* copy = new std::string(line);
        if (!PostMessageW(target_hwnd, kMsgExtractProgress, 0, reinterpret_cast<LPARAM>(copy))) {
          delete copy;
        }
      },
      [target_hwnd](const ExtractResult& result) {
        auto* copy = new ExtractResult(result);
        if (!PostMessageW(target_hwnd, kMsgExtractComplete, 0, reinterpret_cast<LPARAM>(copy))) {
          delete copy;
        }
      });

  if (!started) {
    SetBusyState(false);
    RefreshValidation();
    MessageBoxW(hwnd_, L"Failed to start ISO extraction process.", L"Extraction Error",
                MB_OK | MB_ICONERROR);
  }
}

void LauncherWindow::OnExtractProgress(const std::string& line) {
  if (!line.empty()) {
    SetStatusText(L"Extracting Disc Image...", Utf8ToWide(line), kColorStatusWarn);
  }
}

void LauncherWindow::OnExtractComplete(const ExtractResult& result) {
  SetBusyState(false);
  if (result.ok) {
    const std::string dest_utf8 = PathToUtf8ForwardSlash(pending_extract_dest_);
    updating_path_text_ = true;
    SetWindowTextW(edit_game_path_, Utf8ToWide(dest_utf8).c_str());
    updating_path_text_ = false;
    RefreshValidation();
    RefreshShaderCacheStatus();
    MessageBoxW(hwnd_, L"Disc image extracted successfully. Game path updated.",
                L"Extraction Complete", MB_OK | MB_ICONINFORMATION);
  } else {
    RefreshValidation();
    RefreshShaderCacheStatus();
    const std::wstring msg = result.message.empty()
                                 ? (L"Extraction failed (exit code " +
                                    std::to_wstring(result.exit_code) + L").")
                                 : Utf8ToWide(result.message);
    MessageBoxW(hwnd_, msg.c_str(), L"Extraction Failed", MB_OK | MB_ICONERROR);
  }
}

bool LauncherWindow::OnCompileShaders(bool from_play_prompt) {
  RefreshValidation();
  RefreshShaderCacheStatus();

  if (shader_status_.state == ShaderCacheState::kMissingCompiler) {
    const std::wstring msg =
        std::wstring(ActiveGameCompilerName()) + L" was not found next to " +
        ActiveGameExeName() +
        L".\n\nPlease build the project first so the offline shader compiler is available.";
    MessageBoxW(hwnd_, msg.c_str(), L"Shader Compiler Not Found", MB_OK | MB_ICONERROR);
    return false;
  }

  if (!validation_.valid || shader_status_.state == ShaderCacheState::kMissingGameData) {
    const std::wstring default_reason =
        IsAcvdActive()
            ? L"Select a valid extracted AC:VD game folder (with default.xex and bind/dvdbnd5_layer0.bhd) "
              L"before compiling shaders."
            : L"Select a valid extracted AC:FA game folder (with default.xex and bind/boot_2nd.bnd) "
              L"before compiling shaders.";
    const std::wstring reason =
        shader_status_.reason.empty() ? default_reason : Utf8ToWide(shader_status_.reason);
    MessageBoxW(hwnd_, reason.c_str(), L"Game Files Required", MB_OK | MB_ICONWARNING);
    return false;
  }

  bool force = false;
  if (!from_play_prompt && shader_status_.state == ShaderCacheState::kCompiled) {
    const wchar_t* recompile_q =
        IsAcvdActive()
            ? L"Shaders are already compiled for this GPU and configuration.\n\n"
              L"Recompile all AC:VD shaders and D3D12 pipelines anyway?"
            : L"Shaders are already compiled for this GPU and configuration.\n\n"
              L"Recompile all shaders and terrain tessellation pipelines anyway?";
    const int choice =
        MessageBoxW(hwnd_, recompile_q, L"Shaders Already Compiled", MB_YESNO | MB_ICONQUESTION);
    if (choice != IDYES) {
      return true;
    }
    force = true;
  }

  // Persist current UI settings into the active game TOML so the compiler reads the exact config.
  std::string save_err;
  if (!SaveCurrentSettings(&save_err)) {
    const std::wstring msg =
        save_err.empty()
            ? (std::wstring(L"Failed to save ") + ActiveGameTomlName() +
               L" before compiling shaders.")
            : Utf8ToWide(save_err);
    MessageBoxW(hwnd_, msg.c_str(), L"Save Failed", MB_OK | MB_ICONERROR);
    return false;
  }

  const ShaderProgressDialogResult dlg_res =
      ShaderProgressDialog::Run(hwnd_, instance_, dpi_, paths_, settings_, gpu_info_, force);

  RefreshShaderCacheStatus();
  UpdateFooterSummary();
  return dlg_res.compiled_ok;
}

bool LauncherWindow::OnBakeNeuralPbr() {
  if (IsAcvdActive()) {
    MessageBoxW(
        hwnd_,
        L"AC: Verdict Day generates and caches DirectML Neural PBR maps automatically "
        L"asynchronously in-game, so an offline pre-bake is not required.",
        L"Neural PBR Auto-Cached", MB_OK | MB_ICONINFORMATION);
    return false;
  }
  RefreshValidation();
  RefreshShaderCacheStatus();

  if (shader_status_.state == ShaderCacheState::kMissingCompiler) {
    MessageBoxW(hwnd_,
                L"acfa_shader_compiler.exe was not found next to acfa.exe.\n\n"
                L"Please build the project first so the offline Neural PBR pre-baker is available.",
                L"Compiler Not Found", MB_OK | MB_ICONERROR);
    return false;
  }

  if (!validation_.valid || shader_status_.state == ShaderCacheState::kMissingGameData) {
    MessageBoxW(hwnd_,
                L"Select a valid extracted AC:FA game folder (with default.xex and bind/model/*.bnd) "
                L"before pre-baking Neural PBR textures.",
                L"Game Files Required", MB_OK | MB_ICONWARNING);
    return false;
  }

  std::string save_err;
  if (!SaveCurrentSettings(&save_err)) {
    const std::wstring msg =
        save_err.empty() ? L"Failed to save acfa.toml before pre-baking Neural PBR."
                         : Utf8ToWide(save_err);
    MessageBoxW(hwnd_, msg.c_str(), L"Save Failed", MB_OK | MB_ICONERROR);
    return false;
  }

  const ShaderProgressDialogResult dlg_res = ShaderProgressDialog::Run(
      hwnd_, instance_, dpi_, paths_, settings_, gpu_info_, /*force=*/false,
      ShaderCompileMode::kBakePbrOnly);
  return dlg_res.compiled_ok;
}

void LauncherWindow::StartBackgroundUpdateCheck() {
  if (is_extracting_ || is_checking_update_ || is_fetching_releases_ || is_auto_checking_update_ ||
      is_downloading_update_ || is_unpacking_update_) {
    return;
  }

  is_auto_checking_update_ = true;
  HWND target_hwnd = hwnd_;
  const bool started = updater_.StartCheck(
      GetGitHubRepoSlug(), GetCurrentLauncherVersionString(),
      [target_hwnd](const UpdateCheckResult& result) {
        auto* copy = new UpdateCheckResult(result);
        if (!PostMessageW(target_hwnd, kMsgUpdateCheckComplete, 0,
                          reinterpret_cast<LPARAM>(copy))) {
          delete copy;
        }
      });

  if (!started) {
    is_auto_checking_update_ = false;
  }
}

void LauncherWindow::OnCheckOrCancelUpdate() {
  if (is_downloading_update_) {
    updater_.Cancel();
    SetUpdateFooterStatus(L"Cancelling update download...", update_progress_fraction_, false);
    return;
  }
  if (is_extracting_ || is_checking_update_ || is_fetching_releases_ || is_unpacking_update_) {
    return;
  }
  if (is_auto_checking_update_) {
    // Promote the in-flight silent startup check to a manual check so we don't spawn a second thread.
    is_auto_checking_update_ = false;
    is_checking_update_ = true;
    SetUpdateFooterStatus(L"Checking GitHub for updates...", -1.0, false);
    RefreshInteractiveControlStates();
    return;
  }

  is_checking_update_ = true;
  SetUpdateFooterStatus(L"Checking GitHub for updates...", -1.0, false);
  RefreshInteractiveControlStates();

  HWND target_hwnd = hwnd_;
  const bool started = updater_.StartCheck(
      GetGitHubRepoSlug(), GetCurrentLauncherVersionString(),
      [target_hwnd](const UpdateCheckResult& result) {
        auto* copy = new UpdateCheckResult(result);
        if (!PostMessageW(target_hwnd, kMsgUpdateCheckComplete, 0,
                          reinterpret_cast<LPARAM>(copy))) {
          delete copy;
        }
      });

  if (!started) {
    is_checking_update_ = false;
    SetUpdateFooterStatus(L"", -1.0, false);
    RefreshInteractiveControlStates();
    MessageBoxW(hwnd_, L"Failed to start update check.", L"Update Error", MB_OK | MB_ICONERROR);
  }
}

bool LauncherWindow::ShowUpdateAvailableDialog(const UpdateCheckResult& result) {
  constexpr wchar_t kDlgClassName[] = L"AcfaUpdateAvailableDialog";
  constexpr int kDlgLogicalW = 560;
  constexpr int kDlgLogicalH = 440;
  constexpr WORD kIdNotesEdit = 3001;
  constexpr UINT_PTR kDlgBtnSubclassId = 2;

  struct DlgState {
    LauncherWindow* owner = nullptr;
    const UpdateCheckResult* result = nullptr;
    HWND dlg_hwnd = nullptr;
    HWND edit_notes = nullptr;
    HWND btn_yes = nullptr;
    HWND btn_no = nullptr;
    HWND hovered_btn = nullptr;
    std::wstring title_line;
    std::wstring meta_line;
    std::wstring preserve_note;
    bool preserve_warn = false;
    bool done = false;
    bool accepted = false;
  };

  DlgState state;
  state.owner = this;
  state.result = &result;

  const std::wstring new_tag_w = Utf8ToWide(result.release.tag_name);
  const std::wstring rel_name_w = Utf8ToWide(result.release.name);
  const std::wstring cur_ver_w = Utf8ToWide(result.current_version);
  state.title_line = L"Update Available: " + new_tag_w;
  if (!rel_name_w.empty() && rel_name_w != new_tag_w &&
      rel_name_w.find(new_tag_w) == std::wstring::npos) {
    state.title_line += L" \u2014 " + rel_name_w;
  }

  state.meta_line = L"Installed: v" + cur_ver_w + L"  \u2022  Latest: " + new_tag_w;
  if (result.release.selected_asset.size > 0) {
    const double size_mb =
        static_cast<double>(result.release.selected_asset.size) / (1024.0 * 1024.0);
    wchar_t size_buf[64]{};
    swprintf_s(size_buf, L"%.1f MB", size_mb);
    state.meta_line += L"  \u2022  Size: " + std::wstring(size_buf);
  }

  state.preserve_note =
      L"Your config (acfa.toml, acfa_f6_settings.ini) and saves will be preserved. "
      L"The launcher will close and relaunch automatically after installing.";
  if (!paths_.repo_root.empty()) {
    state.preserve_warn = true;
    state.preserve_note +=
        L"\nDev repo detected \u2014 release files will unpack into: " +
        paths_.launcher_dir.wstring();
  }

  static SUBCLASSPROC s_btn_subclass = [](HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
                                          UINT_PTR subclass_id, DWORD_PTR ref_data) -> LRESULT {
    auto* st = reinterpret_cast<DlgState*>(ref_data);
    if (st) {
      switch (msg) {
        case WM_MOUSEMOVE:
          if (st->hovered_btn != hwnd) {
            HWND prev = st->hovered_btn;
            st->hovered_btn = hwnd;
            if (prev) {
              InvalidateRect(prev, nullptr, FALSE);
            }
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            TrackMouseEvent(&tme);
            InvalidateRect(hwnd, nullptr, FALSE);
          }
          break;
        case WM_MOUSELEAVE:
          if (st->hovered_btn == hwnd) {
            st->hovered_btn = nullptr;
            InvalidateRect(hwnd, nullptr, FALSE);
          }
          break;
        case WM_NCDESTROY:
          RemoveWindowSubclass(hwnd, s_btn_subclass, subclass_id);
          break;
        default:
          break;
      }
    }
    return DefSubclassProc(hwnd, msg, wparam, lparam);
  };

  auto dlg_wndproc = [](HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) -> LRESULT {
    DlgState* st = nullptr;
    if (msg == WM_NCCREATE) {
      auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
      st = static_cast<DlgState*>(cs->lpCreateParams);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
      st->dlg_hwnd = hwnd;
    } else {
      st = reinterpret_cast<DlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (!st || !st->owner) {
      return DefWindowProcW(hwnd, msg, wparam, lparam);
    }

    LauncherWindow* owner = st->owner;
    switch (msg) {
      case WM_CREATE: {
        BOOL dark = TRUE;
        if (FAILED(DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark)))) {
          DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkModeFallback, &dark, sizeof(dark));
        }

        st->edit_notes = CreateWindowExW(
            0, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY |
                ES_AUTOVSCROLL,
            owner->Scale(26), owner->Scale(104), owner->Scale(508), owner->Scale(220), hwnd,
            reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdNotesEdit)), owner->instance_,
            nullptr);
        SendMessageW(st->edit_notes, WM_SETFONT, reinterpret_cast<WPARAM>(owner->font_body_), TRUE);
        TrySetDarkTheme(st->edit_notes, L"DarkMode_Explorer");
        const std::wstring notes_w =
            Utf8ToWide(FormatReleaseNotesForDisplay(st->result->release.body));
        SetWindowTextW(st->edit_notes, notes_w.c_str());

        auto make_dlg_btn = [&](WORD id, const wchar_t* text, int x, int y, int w, int h) -> HWND {
          HWND btn = CreateWindowExW(
              0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
              owner->Scale(x), owner->Scale(y), owner->Scale(w), owner->Scale(h), hwnd,
              reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), owner->instance_, nullptr);
          SetWindowSubclass(btn, s_btn_subclass, kDlgBtnSubclassId,
                            reinterpret_cast<DWORD_PTR>(st));
          return btn;
        };

        st->btn_no = make_dlg_btn(IDCANCEL, L"No", 338, 384, 92, 36);
        st->btn_yes = make_dlg_btn(IDYES, L"Yes, Update", 438, 384, 104, 36);
        return 0;
      }

      case WM_ERASEBKGND:
        return 1;

      case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT client{};
        GetClientRect(hwnd, &client);

        HDC mem_dc = CreateCompatibleDC(hdc);
        HBITMAP mem_bmp = CreateCompatibleBitmap(hdc, client.right, client.bottom);
        HGDIOBJ old_bmp = SelectObject(mem_dc, mem_bmp);

        FillRect(mem_dc, &client, owner->bg_brush_);

        Gdiplus::Graphics g(mem_dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

        // Top 2px amber accent strip.
        Gdiplus::SolidBrush accent_brush(ToGdipColor(kColorAccent, 240));
        g.FillRectangle(&accent_brush, 0, 0, client.right, std::max(2, owner->Scale(2)));

        // Rounded dark frame for release notes EDIT box.
        FillAndStrokeRoundRect(
            g, static_cast<Gdiplus::REAL>(owner->Scale(18)),
            static_cast<Gdiplus::REAL>(owner->Scale(96)),
            static_cast<Gdiplus::REAL>(owner->Scale(524)),
            static_cast<Gdiplus::REAL>(owner->Scale(236)),
            static_cast<Gdiplus::REAL>(owner->Scale(8)),
            ToGdipColor(kColorEditBg, 255), ToGdipColor(kColorEditBorder, 230), 1.0f);

        // Subtle divider above bottom question/buttons row.
        Gdiplus::Pen div_pen(Gdiplus::Color(135, 62, 74, 92), 1.0f);
        g.DrawLine(&div_pen, static_cast<Gdiplus::REAL>(owner->Scale(18)),
                   static_cast<Gdiplus::REAL>(owner->Scale(376)),
                   static_cast<Gdiplus::REAL>(owner->Scale(542)),
                   static_cast<Gdiplus::REAL>(owner->Scale(376)));

        SetBkMode(mem_dc, TRANSPARENT);

        // Title
        SelectObject(mem_dc, owner->font_title_);
        SetTextColor(mem_dc, kColorText);
        RECT title_rc = owner->ScaleRect(18, 14, 524, 24);
        DrawTextW(mem_dc, st->title_line.c_str(), -1, &title_rc,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

        // Metadata line
        SelectObject(mem_dc, owner->font_small_);
        SetTextColor(mem_dc, kColorMuted);
        RECT meta_rc = owner->ScaleRect(18, 40, 524, 18);
        DrawTextW(mem_dc, st->meta_line.c_str(), -1, &meta_rc,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

        // Section header
        SelectObject(mem_dc, owner->font_section_);
        SetTextColor(mem_dc, kColorAccent);
        RECT hdr_rc = owner->ScaleRect(18, 72, 524, 18);
        DrawTextW(mem_dc, L"WHAT'S NEW / RELEASE NOTES", -1, &hdr_rc,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

        // Preservation / dev repo note
        SelectObject(mem_dc, owner->font_small_);
        SetTextColor(mem_dc, st->preserve_warn ? kColorStatusWarn : kColorMuted);
        RECT note_rc = owner->ScaleRect(18, 338, 524, 34);
        DrawTextW(mem_dc, st->preserve_note.c_str(), -1, &note_rc,
                  DT_LEFT | DT_VCENTER | DT_WORDBREAK | DT_END_ELLIPSIS | DT_NOPREFIX);

        // Question prompt
        SelectObject(mem_dc, owner->font_body_bold_);
        SetTextColor(mem_dc, kColorText);
        RECT q_rc = owner->ScaleRect(18, 384, 306, 36);
        DrawTextW(mem_dc, L"Do you want to update now?", -1, &q_rc,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

        BitBlt(hdc, 0, 0, client.right, client.bottom, mem_dc, 0, 0, SRCCOPY);
        SelectObject(mem_dc, old_bmp);
        DeleteObject(mem_bmp);
        DeleteDC(mem_dc);
        EndPaint(hwnd, &ps);
        return 0;
      }

      case WM_CTLCOLORSTATIC:
      case WM_CTLCOLOREDIT: {
        HDC hdc = reinterpret_cast<HDC>(wparam);
        SetTextColor(hdc, kColorText);
        SetBkColor(hdc, kColorEditBg);
        return reinterpret_cast<LRESULT>(owner->edit_brush_);
      }

      case WM_DRAWITEM: {
        const auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lparam);
        if (!dis || dis->CtlType != ODT_BUTTON) {
          break;
        }
        const bool is_yes = (dis->CtlID == IDYES);
        const bool is_pressed = (dis->itemState & ODS_SELECTED) != 0;
        const bool is_hovered = (dis->hwndItem == st->hovered_btn);

        HDC hdc = dis->hDC;
        RECT rc = dis->rcItem;
        FillRect(hdc, &rc, owner->bg_brush_);

        Gdiplus::Graphics g(hdc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

        Gdiplus::Color fill;
        Gdiplus::Color border;
        COLORREF text_color = kColorText;
        if (is_yes) {
          const COLORREF c =
              is_pressed ? kColorAccentPressed : (is_hovered ? kColorAccentHover : kColorAccent);
          fill = ToGdipColor(c, 245);
          border = ToGdipColor(c, 255);
          text_color = RGB(0x10, 0x13, 0x18);
        } else {
          const COLORREF c = is_pressed ? kColorSecondaryPressed
                                        : (is_hovered ? kColorSecondaryHover : kColorSecondary);
          fill = ToGdipColor(c, is_hovered ? 235 : 215);
          border = is_hovered ? Gdiplus::Color(235, 0x5A, 0x6A, 0x80)
                              : ToGdipColor(kColorSecondaryBorder, 200);
          text_color = kColorText;
        }

        FillAndStrokeRoundRect(g, static_cast<Gdiplus::REAL>(rc.left),
                               static_cast<Gdiplus::REAL>(rc.top),
                               static_cast<Gdiplus::REAL>(rc.right - rc.left),
                               static_cast<Gdiplus::REAL>(rc.bottom - rc.top),
                               static_cast<Gdiplus::REAL>(owner->Scale(7)), fill, border, 1.0f);

        std::wstring label = GetControlText(dis->hwndItem);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, text_color);
        HGDIOBJ old_font = SelectObject(hdc, owner->font_button_);
        DrawTextW(hdc, label.c_str(), -1, &rc,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(hdc, old_font);
        return TRUE;
      }

      case WM_COMMAND: {
        const WORD id = LOWORD(wparam);
        if (id == IDYES) {
          st->accepted = true;
          st->done = true;
          return 0;
        }
        if (id == IDCANCEL) {
          st->accepted = false;
          st->done = true;
          return 0;
        }
        break;
      }

      case WM_CLOSE:
        st->accepted = false;
        st->done = true;
        return 0;

      default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
  };

  static bool s_class_registered = false;
  if (!s_class_registered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = dlg_wndproc;
    wc.hInstance = instance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kDlgClassName;
    if (RegisterClassExW(&wc) != 0) {
      s_class_registered = true;
    }
  }

  constexpr DWORD kDlgStyle = WS_POPUP | WS_CAPTION | WS_SYSMENU;
  RECT desired{0, 0, Scale(kDlgLogicalW), Scale(kDlgLogicalH)};
  AdjustWindowRectExForDpi(&desired, kDlgStyle, FALSE, 0, dpi_);
  const int dlg_w = desired.right - desired.left;
  const int dlg_h = desired.bottom - desired.top;

  RECT parent_rc{};
  GetWindowRect(hwnd_, &parent_rc);
  int pos_x = parent_rc.left + ((parent_rc.right - parent_rc.left) - dlg_w) / 2;
  int pos_y = parent_rc.top + ((parent_rc.bottom - parent_rc.top) - dlg_h) / 2;

  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
  if (GetMonitorInfoW(mon, &mi)) {
    const RECT& wa = mi.rcWork;
    if (pos_x + dlg_w > wa.right) pos_x = wa.right - dlg_w;
    if (pos_y + dlg_h > wa.bottom) pos_y = wa.bottom - dlg_h;
    if (pos_x < wa.left) pos_x = wa.left;
    if (pos_y < wa.top) pos_y = wa.top;
  }

  HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, kDlgClassName, L"Update Available", kDlgStyle,
                             pos_x, pos_y, dlg_w, dlg_h, hwnd_, nullptr, instance_, &state);
  if (!dlg) {
    return false;
  }

  EnableWindow(hwnd_, FALSE);
  ShowWindow(dlg, SW_SHOW);
  UpdateWindow(dlg);
  if (state.edit_notes) {
    SendMessageW(state.edit_notes, EM_SETSEL, 0, 0);
  }
  if (state.btn_yes) {
    SetFocus(state.btn_yes);
  }

  MSG msg{};
  while (!state.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
    if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
      state.accepted = false;
      state.done = true;
      break;
    }
    if (!IsDialogMessageW(dlg, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
  if (msg.message == WM_QUIT) {
    PostQuitMessage(static_cast<int>(msg.wParam));
  }

  // Re-enable parent BEFORE destroying modal dialog so focus returns cleanly to launcher.
  EnableWindow(hwnd_, TRUE);
  DestroyWindow(dlg);
  SetForegroundWindow(hwnd_);
  return state.accepted;
}

void LauncherWindow::OnUpdateCheckComplete(const UpdateCheckResult& result) {
  const bool was_auto_check = is_auto_checking_update_ && !is_checking_update_;
  is_auto_checking_update_ = false;
  is_checking_update_ = false;

  if (was_auto_check) {
    if (result.ok && result.update_available) {
      has_new_version_available_ = true;
      InvalidateUpdateBanner();
    }
    return;
  }

  RefreshInteractiveControlStates();

  if (!result.ok) {
    SetUpdateFooterStatus(L"", -1.0, false);
    const std::wstring msg = result.error.empty()
                                 ? L"Could not check GitHub Releases for updates."
                                 : Utf8ToWide(result.error);
    MessageBoxW(hwnd_, msg.c_str(), L"Update Check Failed", MB_OK | MB_ICONERROR);
    return;
  }

  if (!result.update_available) {
    if (has_new_version_available_) {
      has_new_version_available_ = false;
      InvalidateUpdateBanner();
    }
    const std::wstring ver_w = Utf8ToWide(result.current_version);
    SetUpdateFooterStatus(L"Up to date (v" + ver_w + L")", -1.0, true);
    const std::wstring msg =
        L"No new updates available.\n\nYou are already running the latest version (v" + ver_w +
        L").";
    MessageBoxW(hwnd_, msg.c_str(), L"Check for Updates", MB_OK | MB_ICONINFORMATION);
    return;
  }

  has_new_version_available_ = true;
  InvalidateUpdateBanner();

  const std::wstring new_tag_w = Utf8ToWide(result.release.tag_name);
  if (result.release.selected_asset.download_url.empty()) {
    SetUpdateFooterStatus(L"Update available: " + new_tag_w + L" (no win-x64 zip)", -1.0, false);
    const std::wstring msg =
        L"A newer release (" + new_tag_w +
        L") was found on GitHub, but no Windows x64 .zip archive is attached to it.\n\n"
        L"Please check the GitHub Releases page manually.";
    MessageBoxW(hwnd_, msg.c_str(), L"Update Available", MB_OK | MB_ICONWARNING);
    return;
  }

  if (!ShowUpdateAvailableDialog(result)) {
    SetUpdateFooterStatus(L"Update available: " + new_tag_w, -1.0, false);
    return;
  }

  StartReleaseDownload(result.release);
}

void LauncherWindow::StartReleaseDownload(const ReleaseInfo& release) {
  const std::wstring tag_w = Utf8ToWide(release.tag_name);
  is_downloading_update_ = true;
  is_unpacking_update_ = false;
  SetUpdateFooterStatus(L"Downloading " + tag_w + L"...", 0.0, false);
  RefreshInteractiveControlStates();

  HWND target_hwnd = hwnd_;
  const bool started = updater_.StartDownloadAndUnpack(
      release,
      [target_hwnd](const DownloadProgress& progress) {
        auto* copy = new DownloadProgress(progress);
        if (!PostMessageW(target_hwnd, kMsgUpdateProgress, 0,
                          reinterpret_cast<LPARAM>(copy))) {
          delete copy;
        }
      },
      [target_hwnd](const UpdatePrepareResult& prep) {
        auto* copy = new UpdatePrepareResult(prep);
        if (!PostMessageW(target_hwnd, kMsgUpdatePrepareComplete, 0,
                          reinterpret_cast<LPARAM>(copy))) {
          delete copy;
        }
      });

  if (!started) {
    is_downloading_update_ = false;
    is_unpacking_update_ = false;
    SetUpdateFooterStatus(L"", -1.0, false);
    RefreshInteractiveControlStates();
    MessageBoxW(hwnd_, L"Failed to start build download.", L"Download Error", MB_OK | MB_ICONERROR);
  }
}

void LauncherWindow::OnRevertVersion() {
  if (is_extracting_ || is_checking_update_ || is_fetching_releases_ || is_downloading_update_ ||
      is_unpacking_update_) {
    return;
  }
  if (is_auto_checking_update_ || updater_.IsBusy()) {
    MessageBoxW(hwnd_,
                L"A background GitHub check is still finishing. Please click Revert Build again "
                L"in a moment.",
                L"Revert Build", MB_OK | MB_ICONINFORMATION);
    return;
  }

  is_fetching_releases_ = true;
  SetUpdateFooterStatus(L"Loading prior builds from GitHub...", -1.0, false);
  RefreshInteractiveControlStates();

  HWND target_hwnd = hwnd_;
  const bool started = updater_.StartFetchReleases(
      GetGitHubRepoSlug(), GetCurrentLauncherVersionString(),
      [target_hwnd](const ReleaseListResult& result) {
        auto* copy = new ReleaseListResult(result);
        if (!PostMessageW(target_hwnd, kMsgReleaseListComplete, 0,
                          reinterpret_cast<LPARAM>(copy))) {
          delete copy;
        }
      });

  if (!started) {
    is_fetching_releases_ = false;
    SetUpdateFooterStatus(L"", -1.0, false);
    RefreshInteractiveControlStates();
    MessageBoxW(hwnd_, L"Failed to query GitHub Releases.", L"Revert Build", MB_OK | MB_ICONERROR);
  }
}

bool LauncherWindow::ShowRevertVersionDialog(const ReleaseListResult& result,
                                             ReleaseInfo* selected_out) {
  if (!selected_out) {
    return false;
  }
  const SemanticVersion cur_ver = ParseSemanticVersion(result.current_version);
  std::vector<const ReleaseInfo*> candidates;
  candidates.reserve(result.releases.size());
  // Show strictly older builds first, then any other non-current builds clearly labelled.
  for (const auto& rel : result.releases) {
    if (cur_ver.valid && rel.version.valid && CompareVersions(rel.version, cur_ver) == 0) {
      continue;
    }
    if (cur_ver.valid && rel.version.valid && CompareVersions(rel.version, cur_ver) < 0) {
      candidates.push_back(&rel);
    }
  }
  for (const auto& rel : result.releases) {
    if (cur_ver.valid && rel.version.valid && CompareVersions(rel.version, cur_ver) > 0) {
      candidates.push_back(&rel);
    }
  }
  if (candidates.empty()) {
    return false;
  }

  constexpr wchar_t kDlgClassName[] = L"AcfaRevertVersionDialog";
  constexpr int kDlgLogicalW = 580;
  constexpr int kDlgLogicalH = 470;
  constexpr WORD kIdReleaseList = 3101;
  constexpr WORD kIdReleaseNotes = 3102;
  constexpr UINT_PTR kDlgBtnSubclassId = 3;

  struct DlgState {
    LauncherWindow* owner = nullptr;
    const std::vector<const ReleaseInfo*>* candidates = nullptr;
    SemanticVersion cur_ver{};
    std::wstring title_line;
    std::wstring meta_line;
    std::wstring preserve_note;
    bool preserve_warn = false;
    HWND dlg_hwnd = nullptr;
    HWND list_releases = nullptr;
    HWND edit_notes = nullptr;
    HWND btn_install = nullptr;
    HWND btn_cancel = nullptr;
    HWND hovered_btn = nullptr;
    int selected_index = 0;
    bool done = false;
    bool accepted = false;
  };

  DlgState state;
  state.owner = this;
  state.candidates = &candidates;
  state.cur_ver = cur_ver;
  state.title_line = L"Revert to a Prior Build";
  state.meta_line = L"Currently installed: v" + Utf8ToWide(result.current_version) +
                    L"  \u2022  Select a release from GitHub to download & install";
  state.preserve_note =
      L"Your config (acfa.toml, acfa_f6_settings.ini) and saves will be preserved. "
      L"The launcher will download, install, and relaunch automatically.";
  if (!paths_.repo_root.empty()) {
    state.preserve_warn = true;
    state.preserve_note +=
        L"\nDev repo detected \u2014 selected build will unpack into: " +
        paths_.launcher_dir.wstring();
  }

  static SUBCLASSPROC s_btn_subclass = [](HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
                                          UINT_PTR subclass_id, DWORD_PTR ref_data) -> LRESULT {
    auto* st = reinterpret_cast<DlgState*>(ref_data);
    if (st) {
      switch (msg) {
        case WM_MOUSEMOVE:
          if (st->hovered_btn != hwnd) {
            HWND prev = st->hovered_btn;
            st->hovered_btn = hwnd;
            if (prev) InvalidateRect(prev, nullptr, FALSE);
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            TrackMouseEvent(&tme);
            InvalidateRect(hwnd, nullptr, FALSE);
          }
          break;
        case WM_MOUSELEAVE:
          if (st->hovered_btn == hwnd) {
            st->hovered_btn = nullptr;
            InvalidateRect(hwnd, nullptr, FALSE);
          }
          break;
        case WM_NCDESTROY:
          RemoveWindowSubclass(hwnd, s_btn_subclass, subclass_id);
          break;
        default:
          break;
      }
    }
    return DefSubclassProc(hwnd, msg, wparam, lparam);
  };

  auto update_notes_preview = [](DlgState* st) {
    if (!st || !st->edit_notes || !st->candidates) return;
    if (st->selected_index < 0 ||
        static_cast<std::size_t>(st->selected_index) >= st->candidates->size()) {
      SetWindowTextW(st->edit_notes, L"");
      return;
    }
    const ReleaseInfo* rel = (*st->candidates)[static_cast<std::size_t>(st->selected_index)];
    const std::wstring notes_w = Utf8ToWide(FormatReleaseNotesForDisplay(rel->body));
    SetWindowTextW(st->edit_notes, notes_w.c_str());
    SendMessageW(st->edit_notes, EM_SETSEL, 0, 0);
  };

  auto dlg_wndproc = [](HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) -> LRESULT {
    DlgState* st = nullptr;
    if (msg == WM_NCCREATE) {
      auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
      st = static_cast<DlgState*>(cs->lpCreateParams);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
      st->dlg_hwnd = hwnd;
    } else {
      st = reinterpret_cast<DlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (!st || !st->owner) {
      return DefWindowProcW(hwnd, msg, wparam, lparam);
    }

    LauncherWindow* owner = st->owner;
    switch (msg) {
      case WM_CREATE: {
        const BOOL dark = TRUE;
        DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark));
        DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkModeFallback, &dark, sizeof(dark));

        st->list_releases = CreateWindowExW(
            0, L"LISTBOX", nullptr,
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
            owner->Scale(26), owner->Scale(86), owner->Scale(kDlgLogicalW - 52),
            owner->Scale(128), hwnd,
            reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdReleaseList)), owner->instance_,
            nullptr);
        SendMessageW(st->list_releases, WM_SETFONT, reinterpret_cast<WPARAM>(owner->font_body_),
                     TRUE);
        TrySetDarkTheme(st->list_releases, L"DarkMode_Explorer");

        for (const ReleaseInfo* rel : *st->candidates) {
          std::wstring line = Utf8ToWide(rel->tag_name);
          if (st->cur_ver.valid && rel->version.valid) {
            if (CompareVersions(rel->version, st->cur_ver) > 0) {
              line += L" [Newer]";
            }
          }
          if (rel->prerelease) {
            line += L" [Pre-release]";
          }
          if (rel->published_at.size() >= 10) {
            line += L"  \u2022  " + Utf8ToWide(rel->published_at.substr(0, 10));
          }
          if (rel->selected_asset.size > 0) {
            const double mb =
                static_cast<double>(rel->selected_asset.size) / (1024.0 * 1024.0);
            wchar_t sb[32]{};
            swprintf_s(sb, L"%.1f MB", mb);
            line += L"  \u2022  " + std::wstring(sb);
          }
          if (!rel->name.empty() && rel->name != rel->tag_name) {
            line += L"  \u2014  " + Utf8ToWide(rel->name);
          }
          SendMessageW(st->list_releases, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(line.c_str()));
        }
        SendMessageW(st->list_releases, LB_SETCURSEL, 0, 0);

        st->edit_notes = CreateWindowExW(
            0, L"EDIT", nullptr,
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_LEFT | ES_MULTILINE | ES_AUTOVSCROLL |
                ES_READONLY,
            owner->Scale(26), owner->Scale(242), owner->Scale(kDlgLogicalW - 52),
            owner->Scale(106), hwnd,
            reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdReleaseNotes)), owner->instance_,
            nullptr);
        SendMessageW(st->edit_notes, WM_SETFONT, reinterpret_cast<WPARAM>(owner->font_small_),
                     TRUE);
        TrySetDarkTheme(st->edit_notes, L"DarkMode_Explorer");

        const int btn_y = kDlgLogicalH - 52;
        st->btn_install = CreateWindowExW(
            0, L"BUTTON", L"Install Selected Build",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            owner->Scale(kDlgLogicalW - 310), owner->Scale(btn_y), owner->Scale(174),
            owner->Scale(34), hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDOK)),
            owner->instance_, nullptr);
        st->btn_cancel = CreateWindowExW(
            0, L"BUTTON", L"Cancel",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            owner->Scale(kDlgLogicalW - 126), owner->Scale(btn_y), owner->Scale(106),
            owner->Scale(34), hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDCANCEL)),
            owner->instance_, nullptr);
        SetWindowSubclass(st->btn_install, s_btn_subclass, kDlgBtnSubclassId,
                          reinterpret_cast<DWORD_PTR>(st));
        SetWindowSubclass(st->btn_cancel, s_btn_subclass, kDlgBtnSubclassId,
                          reinterpret_cast<DWORD_PTR>(st));
        return 0;
      }

      case WM_ERASEBKGND:
        return 1;

      case WM_CTLCOLORLISTBOX:
      case WM_CTLCOLOREDIT:
      case WM_CTLCOLORSTATIC: {
        HDC hdc = reinterpret_cast<HDC>(wparam);
        SetTextColor(hdc, kColorText);
        SetBkColor(hdc, kColorEditBg);
        return reinterpret_cast<LRESULT>(owner->edit_brush_);
      }

      case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT client{};
        GetClientRect(hwnd, &client);

        HDC mem_dc = CreateCompatibleDC(hdc);
        HBITMAP mem_bmp = CreateCompatibleBitmap(hdc, client.right, client.bottom);
        HGDIOBJ old_bmp = SelectObject(mem_dc, mem_bmp);
        FillRect(mem_dc, &client, owner->bg_brush_);

        Gdiplus::Graphics g(mem_dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

        Gdiplus::LinearGradientBrush strip(
            Gdiplus::Point(0, 0), Gdiplus::Point(client.right, 0),
            ToGdipColor(kColorAccentPressed, 240), ToGdipColor(kColorAccentHover, 255));
        g.FillRectangle(&strip, 0, 0, client.right, std::max(2, owner->Scale(2)));

        // List card frame
        FillAndStrokeRoundRect(g, static_cast<Gdiplus::REAL>(owner->Scale(20)),
                               static_cast<Gdiplus::REAL>(owner->Scale(80)),
                               static_cast<Gdiplus::REAL>(owner->Scale(kDlgLogicalW - 40)),
                               static_cast<Gdiplus::REAL>(owner->Scale(140)),
                               static_cast<Gdiplus::REAL>(owner->Scale(8)),
                               ToGdipColor(kColorEditBg, 255),
                               ToGdipColor(kColorCardBorder, 220), 1.0f);

        // Release notes card frame
        FillAndStrokeRoundRect(g, static_cast<Gdiplus::REAL>(owner->Scale(20)),
                               static_cast<Gdiplus::REAL>(owner->Scale(236)),
                               static_cast<Gdiplus::REAL>(owner->Scale(kDlgLogicalW - 40)),
                               static_cast<Gdiplus::REAL>(owner->Scale(118)),
                               static_cast<Gdiplus::REAL>(owner->Scale(8)),
                               ToGdipColor(kColorEditBg, 255),
                               ToGdipColor(kColorCardBorder, 220), 1.0f);

        SetBkMode(mem_dc, TRANSPARENT);
        SelectObject(mem_dc, owner->font_section_);
        SetTextColor(mem_dc, kColorText);
        RECT t_rc = owner->ScaleRect(20, 14, kDlgLogicalW - 40, 24);
        DrawTextW(mem_dc, st->title_line.c_str(), -1, &t_rc,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

        SelectObject(mem_dc, owner->font_small_);
        SetTextColor(mem_dc, kColorMuted);
        RECT m_rc = owner->ScaleRect(20, 40, kDlgLogicalW - 40, 18);
        DrawTextW(mem_dc, st->meta_line.c_str(), -1, &m_rc,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

        SelectObject(mem_dc, owner->font_body_bold_);
        SetTextColor(mem_dc, kColorAccent);
        RECT l_rc = owner->ScaleRect(20, 62, 220, 16);
        DrawTextW(mem_dc, L"AVAILABLE BUILDS", -1, &l_rc,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

        RECT n_rc = owner->ScaleRect(20, 220, 220, 16);
        DrawTextW(mem_dc, L"RELEASE NOTES", -1, &n_rc,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

        SelectObject(mem_dc, owner->font_small_);
        SetTextColor(mem_dc, st->preserve_warn ? kColorStatusWarn : kColorMuted);
        RECT p_rc = owner->ScaleRect(20, 360, kDlgLogicalW - 40, 48);
        DrawTextW(mem_dc, st->preserve_note.c_str(), -1, &p_rc,
                  DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);

        BitBlt(hdc, 0, 0, client.right, client.bottom, mem_dc, 0, 0, SRCCOPY);
        SelectObject(mem_dc, old_bmp);
        DeleteObject(mem_bmp);
        DeleteDC(mem_dc);
        EndPaint(hwnd, &ps);
        return 0;
      }

      case WM_DRAWITEM: {
        const auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lparam);
        if (!dis || dis->CtlType != ODT_BUTTON) break;
        const bool primary = (dis->CtlID == IDOK);
        const bool pressed = (dis->itemState & ODS_SELECTED) != 0;
        const bool hovered = (dis->hwndItem == st->hovered_btn);

        HDC hdc = dis->hDC;
        RECT rc = dis->rcItem;
        FillRect(hdc, &rc, owner->bg_brush_);

        Gdiplus::Graphics g(hdc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::Color fill;
        Gdiplus::Color border;
        COLORREF text_col = kColorText;
        if (primary) {
          const COLORREF c =
              pressed ? kColorAccentPressed : (hovered ? kColorAccentHover : kColorAccent);
          fill = ToGdipColor(c, 255);
          border = fill;
          text_col = RGB(0x10, 0x13, 0x18);
        } else {
          const COLORREF c = pressed ? kColorSecondaryPressed
                                     : (hovered ? kColorSecondaryHover : kColorSecondary);
          fill = ToGdipColor(c, 235);
          border = ToGdipColor(kColorSecondaryBorder, 230);
        }
        FillAndStrokeRoundRect(g, 0.5f, 0.5f,
                               static_cast<Gdiplus::REAL>(rc.right - rc.left) - 1.0f,
                               static_cast<Gdiplus::REAL>(rc.bottom - rc.top) - 1.0f,
                               static_cast<Gdiplus::REAL>(owner->Scale(7)), fill, border, 1.0f);
        std::wstring label = GetControlText(dis->hwndItem);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, text_col);
        HGDIOBJ old_f = SelectObject(hdc, owner->font_button_);
        DrawTextW(hdc, label.c_str(), -1, &rc,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(hdc, old_f);
        return TRUE;
      }

      case WM_COMMAND: {
        const WORD cid = LOWORD(wparam);
        const WORD code = HIWORD(wparam);
        if (cid == kIdReleaseList && (code == LBN_SELCHANGE || code == LBN_DBLCLK)) {
          const LRESULT sel = SendMessageW(st->list_releases, LB_GETCURSEL, 0, 0);
          if (sel != LB_ERR) {
            st->selected_index = static_cast<int>(sel);
            const ReleaseInfo* rel =
                (*st->candidates)[static_cast<std::size_t>(st->selected_index)];
            const std::wstring notes_w = Utf8ToWide(FormatReleaseNotesForDisplay(rel->body));
            SetWindowTextW(st->edit_notes, notes_w.c_str());
            SendMessageW(st->edit_notes, EM_SETSEL, 0, 0);
            if (code == LBN_DBLCLK) {
              st->accepted = true;
              st->done = true;
            }
          }
          return 0;
        }
        if (cid == IDOK && code == BN_CLICKED) {
          const LRESULT sel = SendMessageW(st->list_releases, LB_GETCURSEL, 0, 0);
          if (sel != LB_ERR) {
            st->selected_index = static_cast<int>(sel);
            st->accepted = true;
            st->done = true;
          }
          return 0;
        }
        if (cid == IDCANCEL && code == BN_CLICKED) {
          st->accepted = false;
          st->done = true;
          return 0;
        }
        break;
      }

      case WM_CLOSE:
        st->accepted = false;
        st->done = true;
        return 0;

      default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
  };

  static bool s_registered = false;
  if (!s_registered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = dlg_wndproc;
    wc.hInstance = instance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.lpszClassName = kDlgClassName;
    if (RegisterClassExW(&wc) != 0) {
      s_registered = true;
    }
  }

  constexpr DWORD kStyle = WS_POPUP | WS_CAPTION | WS_SYSMENU;
  RECT desired{0, 0, Scale(kDlgLogicalW), Scale(kDlgLogicalH)};
  AdjustWindowRectExForDpi(&desired, kStyle, FALSE, 0, dpi_);
  const int dlg_w = desired.right - desired.left;
  const int dlg_h = desired.bottom - desired.top;

  RECT parent_rc{};
  GetWindowRect(hwnd_, &parent_rc);
  int pos_x = parent_rc.left + ((parent_rc.right - parent_rc.left) - dlg_w) / 2;
  int pos_y = parent_rc.top + ((parent_rc.bottom - parent_rc.top) - dlg_h) / 2;

  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
  if (GetMonitorInfoW(mon, &mi)) {
    const RECT& wa = mi.rcWork;
    if (pos_x + dlg_w > wa.right) pos_x = wa.right - dlg_w;
    if (pos_y + dlg_h > wa.bottom) pos_y = wa.bottom - dlg_h;
    if (pos_x < wa.left) pos_x = wa.left;
    if (pos_y < wa.top) pos_y = wa.top;
  }

  HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, kDlgClassName, L"Revert to a Prior Build",
                             kStyle, pos_x, pos_y, dlg_w, dlg_h, hwnd_, nullptr, instance_, &state);
  if (!dlg) {
    return false;
  }

  update_notes_preview(&state);
  EnableWindow(hwnd_, FALSE);
  ShowWindow(dlg, SW_SHOW);
  UpdateWindow(dlg);
  if (state.list_releases) {
    SetFocus(state.list_releases);
  }

  MSG msg{};
  while (!state.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
    if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
      state.accepted = false;
      state.done = true;
      break;
    }
    if (!IsDialogMessageW(dlg, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
  if (msg.message == WM_QUIT) {
    PostQuitMessage(static_cast<int>(msg.wParam));
  }

  EnableWindow(hwnd_, TRUE);
  DestroyWindow(dlg);
  SetForegroundWindow(hwnd_);

  if (state.accepted && state.selected_index >= 0 &&
      static_cast<std::size_t>(state.selected_index) < candidates.size()) {
    *selected_out = *candidates[static_cast<std::size_t>(state.selected_index)];
    return true;
  }
  return false;
}

void LauncherWindow::OnReleaseListComplete(const ReleaseListResult& result) {
  is_fetching_releases_ = false;
  SetUpdateFooterStatus(L"", -1.0, false);
  RefreshInteractiveControlStates();

  if (!result.ok) {
    const std::wstring msg = result.error.empty()
                                 ? L"Could not load releases from GitHub."
                                 : Utf8ToWide(result.error);
    MessageBoxW(hwnd_, msg.c_str(), L"Revert Build Failed", MB_OK | MB_ICONERROR);
    return;
  }

  ReleaseInfo chosen;
  if (!ShowRevertVersionDialog(result, &chosen)) {
    const SemanticVersion cur = ParseSemanticVersion(result.current_version);
    bool any_other = false;
    for (const auto& r : result.releases) {
      if (!cur.valid || !r.version.valid || CompareVersions(r.version, cur) != 0) {
        any_other = true;
        break;
      }
    }
    if (!any_other) {
      MessageBoxW(hwnd_,
                  L"No other downloadable builds were found on GitHub Releases.",
                  L"Revert Build", MB_OK | MB_ICONINFORMATION);
    }
    return;
  }

  const std::wstring tag_w = Utf8ToWide(chosen.tag_name);
  const std::wstring confirm =
      L"Download and install build " + tag_w + L"?\n\n"
      L"Your config and saves will be preserved, and the launcher will restart automatically.";
  if (MessageBoxW(hwnd_, confirm.c_str(), L"Confirm Build Switch",
                  MB_YESNO | MB_ICONQUESTION) != IDYES) {
    return;
  }

  StartReleaseDownload(chosen);
}

void LauncherWindow::OnUpdateProgress(const DownloadProgress& progress) {
  if (!is_downloading_update_ && !is_unpacking_update_) {
    return;
  }
  if (progress.unpacking) {
    is_downloading_update_ = false;
    is_unpacking_update_ = true;
    SetUpdateFooterStatus(L"Unpacking update...", 1.0, false);
    RefreshInteractiveControlStates();
    return;
  }
  double frac = 0.0;
  if (progress.total_bytes > 0) {
    frac = static_cast<double>(progress.bytes_downloaded) /
           static_cast<double>(progress.total_bytes);
    frac = std::max(0.0, std::min(1.0, frac));
  }
  SetUpdateFooterStatus(L"Downloading: " + Utf8ToWide(progress.status_text), frac, false);
}

void LauncherWindow::OnUpdatePrepareComplete(const UpdatePrepareResult& result) {
  is_downloading_update_ = false;
  is_unpacking_update_ = false;
  update_progress_fraction_ = -1.0;

  if (result.cancelled) {
    SetUpdateFooterStatus(L"Update cancelled.", -1.0, false);
    RefreshInteractiveControlStates();
    return;
  }

  if (!result.ok) {
    SetUpdateFooterStatus(L"Update failed.", -1.0, false);
    RefreshInteractiveControlStates();
    const std::wstring msg =
        result.error.empty() ? L"Failed to download or unpack the update." : Utf8ToWide(result.error);
    MessageBoxW(hwnd_, msg.c_str(), L"Update Failed", MB_OK | MB_ICONERROR);
    return;
  }

  std::string helper_err;
  if (!LaunchUpdateHelperAndPrepareExit(result.staging_root, result.payload_dir,
                                        paths_.launcher_dir, result.target_version, &helper_err)) {
    std::error_code ec;
    std::filesystem::remove_all(result.staging_root, ec);
    SetUpdateFooterStatus(L"Update failed.", -1.0, false);
    RefreshInteractiveControlStates();
    const std::wstring msg = helper_err.empty()
                                 ? L"Failed to launch updater helper process."
                                 : Utf8ToWide(helper_err);
    MessageBoxW(hwnd_, msg.c_str(), L"Update Failed", MB_OK | MB_ICONERROR);
    return;
  }

  // Exit cleanly so the helper can swap files and relaunch the new launcher.
  DestroyWindow(hwnd_);
}

bool LauncherWindow::SaveCurrentSettings(std::string* error_out) {
  settings_ = GatherSettingsFromControls();
  if (IsAcvdActive()) {
    acvd_settings_ = settings_;
  } else {
    acfa_settings_ = settings_;
  }
  const ConfigIoResult res =
      SaveSettingsForGame(ActiveGameId(), settings_, paths_.acfa_toml, paths_.f6_settings_ini);
  if (!res.ok) {
    if (error_out) {
      *error_out = res.error;
    }
    return false;
  }
  return true;
}

void LauncherWindow::OnSaveConfig() {
  std::string err;
  if (!SaveCurrentSettings(&err)) {
    const std::wstring msg =
        err.empty() ? L"Failed to save configuration files." : Utf8ToWide(err);
    MessageBoxW(hwnd_, msg.c_str(), L"Save Failed", MB_OK | MB_ICONERROR);
    return;
  }
  RefreshValidation();
  RefreshShaderCacheStatus();
  update_status_override_.clear();
  update_progress_fraction_ = -1.0;
  footer_config_text_ =
      L"Saved: " + Utf8ToWide(PathToUtf8ForwardSlash(paths_.f6_settings_ini));
  InvalidateRectLogical(kFooterPillX, kFooterPillY, kFooterPillW, kFooterPillH);
}

void LauncherWindow::RefreshSaveStatus(bool attempt_auto_migrate) {
  if (central_user_root_.empty()) {
    has_central_saves_ = false;
    save_status_line1_ = L"Saves: Central path unavailable";
    save_status_line2_.clear();
    InvalidateRectLogical(kSavePillX, kSavePillY, kSavePillW, kSavePillH);
    return;
  }

  acfa::SaveMigrationResult mig_res;
  if (attempt_auto_migrate) {
    acfa::SaveMigrationOptions opts;
    opts.exe_dir = paths_.config_dir;
    opts.game_data_root = PathFromUtf8(settings_.game_root);
    if (IsAcvdActive()) {
      // Only check AC:VD-local build/repo user folders so AC:FA saves are never imported into AC:VD.
      opts.use_default_system_roots = false;
      if (!paths_.repo_root.empty()) {
        opts.extra_direct_user_roots.push_back(paths_.repo_root / "user");
      }
    }
    mig_res = acfa::MigrateLegacySavesIfNeeded(central_user_root_, opts);
  }

  const auto info = acfa::InspectUserRoot(central_user_root_);
  has_central_saves_ = info.has_saves;
  if (mig_res.migrated) {
    save_status_line1_ = L"Saves: Imported from previous build (" +
                         std::to_wstring(mig_res.files_copied) + L" files)";
  } else if (has_central_saves_) {
    save_status_line1_ = L"Saves: Active (" + std::to_wstring(info.file_count) + L" files)";
  } else {
    save_status_line1_ = L"Saves: None found yet (will start new or import)";
  }
  save_status_line2_ = Utf8ToWide(PathToUtf8ForwardSlash(central_user_root_));
  InvalidateRectLogical(kSavePillX, kSavePillY, kSavePillW, kSavePillH);
}

bool LauncherWindow::RunManualSaveImport(bool allow_replace_existing) {
  if (central_user_root_.empty()) {
    MessageBoxW(hwnd_, L"Could not determine the central save directory.",
                L"Import Save Failed", MB_OK | MB_ICONERROR);
    return false;
  }

  std::filesystem::path init_dir = paths_.config_dir;
  if (init_dir.empty()) {
    init_dir = paths_.launcher_dir;
  }

  const std::wstring build_label = IsAcvdActive() ? L"ACVD-Recomp" : L"ACFA-Recomp";
  const std::wstring title_id_hex = IsAcvdActive() ? L"4E4D0864" : L"465307DA";
  const std::wstring picker_title =
      L"Select Prior " + build_label + L" Build Folder or 'user' Folder";

  for (;;) {
    const std::wstring picked = PickFolder(init_dir, picker_title.c_str());
    if (picked.empty()) {
      return false;
    }

    const std::filesystem::path picked_path(picked);
    init_dir = picked_path;
    const auto resolved = acfa::ResolveUserRootFromPickedFolder(picked_path);
    if (resolved.empty()) {
      const std::wstring no_save_msg =
          std::wstring(L"No ") + ActiveGameDisplayName() +
          L" save data was found in the selected folder.\n\n"
          L"Please select:\n"
          L"  \u2022 Your previous " + build_label + L" build folder\n"
          L"  \u2022 Its 'user' subfolder\n"
          L"  \u2022 Or a save folder inside 'user' (e.g. B13EBABEBABEBABE / " + title_id_hex +
          L")";
      const int retry =
          MessageBoxW(hwnd_, no_save_msg.c_str(), L"No Save Data Found",
                      MB_RETRYCANCEL | MB_ICONWARNING);
      if (retry == IDRETRY) {
        continue;
      }
      return false;
    }

    if (acfa::ArePathsEquivalent(resolved, central_user_root_)) {
      MessageBoxW(hwnd_,
                  L"That folder is already the active central save folder.",
                  L"Already Active", MB_OK | MB_ICONINFORMATION);
      return true;
    }

    const bool target_has_saves = acfa::InspectUserRoot(central_user_root_).has_saves;
    bool overwrite = false;
    if (target_has_saves) {
      if (!allow_replace_existing) {
        return true;
      }
      const std::wstring warn_msg =
          L"Existing save files were found in the central save folder.\n\n"
          L"Back up your current save and replace it with the save from:\n" +
          resolved.wstring();
      const int confirm =
          MessageBoxW(hwnd_, warn_msg.c_str(), L"Replace Existing Save?",
                      MB_YESNO | MB_ICONWARNING);
      if (confirm != IDYES) {
        return false;
      }
      overwrite = true;
    }

    std::filesystem::path backup_dir;
    const auto res = acfa::ImportSavesFromUserRoot(resolved, central_user_root_, overwrite,
                                                   &backup_dir);
    if (!res.migrated) {
      std::wstring err_msg = L"Failed to import save files.";
      if (!res.warnings.empty()) {
        err_msg += L"\n\n" + Utf8ToWide(res.warnings.front());
      }
      MessageBoxW(hwnd_, err_msg.c_str(), L"Import Save Failed", MB_OK | MB_ICONERROR);
      return false;
    }

    has_central_saves_ = true;
    save_status_line1_ =
        L"Saves: Imported (" + std::to_wstring(res.files_copied) + L" files)";
    save_status_line2_ = Utf8ToWide(PathToUtf8ForwardSlash(central_user_root_));
    InvalidateRectLogical(kSavePillX, kSavePillY, kSavePillW, kSavePillH);

    std::wstring ok_msg = L"Imported " + std::to_wstring(res.files_copied) +
                          L" save file(s) into:\n" + central_user_root_.wstring() +
                          L"\n\nOriginal files were preserved.";
    if (!backup_dir.empty()) {
      ok_msg += L"\n\nYour previous central save was backed up to:\n" + backup_dir.wstring();
    }
    MessageBoxW(hwnd_, ok_msg.c_str(), L"Save Imported", MB_OK | MB_ICONINFORMATION);
    return true;
  }
}

void LauncherWindow::OnImportSave() {
  RunManualSaveImport(/*allow_replace_existing=*/true);
}

void LauncherWindow::OnPlay() {
  if (is_game_running_) {
    return;
  }

  std::string err;
  if (!SaveCurrentSettings(&err)) {
    const std::wstring msg =
        err.empty() ? L"Failed to save configuration files." : Utf8ToWide(err);
    MessageBoxW(hwnd_, msg.c_str(), L"Save Failed", MB_OK | MB_ICONERROR);
    return;
  }

  RefreshValidation();
  if (!validation_.valid) {
    const std::wstring msg = std::wstring(L"Please select a valid ") + ActiveGameShortName() +
                             L" ISO, XISO, or extracted game folder first.";
    MessageBoxW(hwnd_, msg.c_str(), L"Game Files Required", MB_OK | MB_ICONWARNING);
    return;
  }

  std::error_code ec;
  if (paths_.acfa_exe.empty() || !std::filesystem::is_regular_file(paths_.acfa_exe, ec)) {
    const std::wstring msg =
        std::wstring(ActiveGameExeName()) + L" was not found. Please build the project first.";
    MessageBoxW(hwnd_, msg.c_str(), L"Executable Not Found", MB_OK | MB_ICONERROR);
    return;
  }

  // Gently offer to precompile shaders when cache isn't ready yet.
  RefreshShaderCacheStatus();
  if (shader_status_.state == ShaderCacheState::kNeedsCompile) {
    const std::wstring short_title = IsAcvdActive() ? L"AC: Verdict Day" : L"AC: For Answer";
    std::wstring prompt =
        L"Shaders have not been compiled yet for your current GPU and settings.\n";
    if (!shader_status_.reason.empty()) {
      prompt += L"(" + Utf8ToWide(shader_status_.reason) + L")\n";
    }
    prompt +=
        L"\nCompiling shaders now takes ~10-20 seconds and eliminates gameplay stutter.\n\n"
        L"  \u2022 Yes: Compile Shaders now, then launch " + short_title + L"\n"
        L"  \u2022 No: Launch " + short_title + L" anyway\n"
        L"  \u2022 Cancel: Return to launcher";

    const int choice = MessageBoxW(hwnd_, prompt.c_str(), L"Compile Shaders Before Playing?",
                                   MB_YESNOCANCEL | MB_ICONQUESTION);
    if (choice == IDCANCEL) {
      return;
    }
    if (choice == IDYES) {
      if (!OnCompileShaders(/*from_play_prompt=*/true)) {
        return;
      }
    }
  }

  RefreshSaveStatus(/*attempt_auto_migrate=*/true);
  if (!central_user_root_.empty() && !has_central_saves_ &&
      !acfa::HasSaveImportPromptBeenDismissed(central_user_root_)) {
    const std::wstring build_label = IsAcvdActive() ? L"ACVD-Recomp" : L"ACFA-Recomp";
    const std::wstring prompt =
        L"No existing save file was found in the central save folder or detected automatically.\n\n"
        L"Do you have a save from an earlier " + build_label + L" build that you'd like to import?\n\n"
        L"  \u2022 Yes: Locate your prior " + build_label + L" build folder (or 'user' folder)\n"
        L"  \u2022 No: Start a new save and don't ask again\n"
        L"  \u2022 Cancel: Return to the launcher";
    const int choice = MessageBoxW(hwnd_, prompt.c_str(), L"Import Existing Save Data?",
                                   MB_YESNOCANCEL | MB_ICONQUESTION);
    if (choice == IDYES) {
      if (!RunManualSaveImport(/*allow_replace_existing=*/false)) {
        return;
      }
    } else if (choice == IDNO) {
      acfa::MarkSaveImportPromptDismissed(central_user_root_);
    } else {
      return;
    }
  }

  const std::wstring exe_w = paths_.acfa_exe.wstring();
  const std::wstring cfg_w = paths_.acfa_toml.wstring();
  const std::wstring game_w = PathFromUtf8(settings_.game_root).wstring();
  const std::wstring work_dir = paths_.acfa_exe.parent_path().wstring();

  auto quote_win32 = [](const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size() + 4);
    out.push_back(L'"');
    std::size_t backslashes = 0;
    for (wchar_t ch : s) {
      if (ch == L'\\') {
        ++backslashes;
      } else if (ch == L'"') {
        out.append(backslashes * 2 + 1, L'\\');
        out.push_back(L'"');
        backslashes = 0;
      } else {
        if (backslashes > 0) {
          out.append(backslashes, L'\\');
          backslashes = 0;
        }
        out.push_back(ch);
      }
    }
    if (backslashes > 0) {
      out.append(backslashes * 2, L'\\');
    }
    out.push_back(L'"');
    return out;
  };
  std::wstring cmd_line = quote_win32(exe_w) + L" --config_file=" + quote_win32(cfg_w) +
                          L" --game_data_root=" + quote_win32(game_w);
  std::vector<wchar_t> cmd_buf(cmd_line.begin(), cmd_line.end());
  cmd_buf.push_back(L'\0');

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};

  const BOOL launched = CreateProcessW(exe_w.c_str(), cmd_buf.data(), nullptr, nullptr, FALSE, 0,
                                       nullptr, work_dir.c_str(), &si, &pi);
  if (!launched) {
    const DWORD last_err = GetLastError();
    const std::wstring msg = std::wstring(L"Failed to launch ") + ActiveGameExeName() +
                             L".\n\n" + FormatWin32Error(last_err);
    MessageBoxW(hwnd_, msg.c_str(), L"Launch Failed", MB_OK | MB_ICONERROR);
    return;
  }

  CloseHandle(pi.hThread);

  StopGameWaitThread();
  game_wait_cancel_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  is_game_running_ = true;
  RefreshInteractiveControlStates();

  // Hide the launcher while the game runs; it automatically returns once the game exits.
  ShowWindow(hwnd_, SW_HIDE);

  HANDLE proc_handle = pi.hProcess;
  HANDLE cancel_event = game_wait_cancel_event_;
  HWND target_hwnd = hwnd_;
  game_wait_thread_ = std::thread([proc_handle, cancel_event, target_hwnd]() {
    DWORD wait_res = WAIT_FAILED;
    if (cancel_event) {
      HANDLE waits[2] = {proc_handle, cancel_event};
      wait_res = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
    } else {
      wait_res = WaitForSingleObject(proc_handle, INFINITE);
    }

    DWORD exit_code = 0;
    if (wait_res == WAIT_OBJECT_0) {
      GetExitCodeProcess(proc_handle, &exit_code);
    }
    CloseHandle(proc_handle);

    if (wait_res == WAIT_OBJECT_0 && target_hwnd && IsWindow(target_hwnd)) {
      PostMessageW(target_hwnd, kMsgGameExited, static_cast<WPARAM>(exit_code), 0);
    }
  });
}

void LauncherWindow::OnGameExited(DWORD /*exit_code*/) {
  StopGameWaitThread();
  is_game_running_ = false;
  hovered_button_ = nullptr;

  // Reload settings & runtime statuses in case F6 settings, shaders, or saves changed in-game.
  settings_ = LoadSettingsForGame(ActiveGameId(), paths_.acfa_toml, paths_.f6_settings_ini);
  if (!IsAcvdActive()) {
    settings_.ssaa_auto_resolved_step = RecommendAutoSsaaStep(
        settings_.resolution_scale, gpu_info_.dedicated_vram_mb,
        settings_.ssaa_calibrated_step);
    acfa_settings_ = settings_;
  } else {
    acvd_settings_ = settings_;
  }

  ApplySettingsToControls(settings_);
  RefreshInteractiveControlStates();
  UpdateFooterSummary();
  RefreshValidation();
  RefreshShaderCacheStatus();
  RefreshSaveStatus(/*attempt_auto_migrate=*/false);

  if (hwnd_) {
    ShowWindow(hwnd_, SW_SHOWNORMAL);
    // Briefly toggle TOPMOST -> NOTOPMOST so Windows reliably surfaces the
    // returning launcher above other windows without keeping it pinned on top.
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetWindowPos(hwnd_, HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(hwnd_);
    SetActiveWindow(hwnd_);
    InvalidateRect(hwnd_, nullptr, TRUE);
    UpdateWindow(hwnd_);
  }
}

void LauncherWindow::OpenExternalUrl(const std::wstring& url, const wchar_t* dialog_title) {
  const HINSTANCE res = ShellExecuteW(hwnd_, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  if (reinterpret_cast<INT_PTR>(res) <= 32) {
    const std::wstring msg =
        L"Could not open your web browser automatically.\n\nPlease visit:\n" + url;
    MessageBoxW(hwnd_, msg.c_str(), dialog_title, MB_OK | MB_ICONWARNING);
  }
}

void LauncherWindow::OnReportBug() {
#ifdef ACFA_GITHUB_REPO_STR
  const std::string repo_slug = ACFA_GITHUB_REPO_STR;
#else
  const std::string repo_slug = "fromsoftserve/ACFA-Recomp";
#endif
  const std::wstring url = L"https://github.com/" + Utf8ToWide(repo_slug) + L"/issues";
  OpenExternalUrl(url, L"Report a Bug");
}

void LauncherWindow::OnOpenPatreon() {
  OpenExternalUrl(L"https://www.patreon.com/c/fromsoftserve", L"Patreon");
}

void LauncherWindow::OnOpenKofi() {
  OpenExternalUrl(L"https://ko-fi.com/fromsoftserve", L"Ko-fi");
}

}  // namespace acfa_launcher
