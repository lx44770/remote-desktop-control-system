#include "ui_theme.h"

#include <gdiplus.h>

#include <cmath>
#include <cwchar>

namespace rdp::ui {
namespace {

bool g_graphics_ready = false;
ULONG_PTR g_gdiplus_token = 0;

Gdiplus::Color ToGdiColor(COLORREF color, BYTE alpha = 255) {
  return Gdiplus::Color(alpha, GetRValue(color), GetGValue(color), GetBValue(color));
}

COLORREF Darken(COLORREF color, double factor) {
  const auto scale = [factor](BYTE value) {
    return static_cast<BYTE>(std::lround(static_cast<double>(value) * factor));
  };
  return RGB(scale(GetRValue(color)), scale(GetGValue(color)), scale(GetBValue(color)));
}

Gdiplus::RectF ToRectF(const RECT& rect) {
  return Gdiplus::RectF(static_cast<Gdiplus::REAL>(rect.left),
                        static_cast<Gdiplus::REAL>(rect.top),
                        static_cast<Gdiplus::REAL>(rect.right - rect.left),
                        static_cast<Gdiplus::REAL>(rect.bottom - rect.top));
}

void AddRoundedRect(Gdiplus::GraphicsPath* path, const Gdiplus::RectF& rect, float radius) {
  if (radius <= 0.0f) {
    path->AddRectangle(rect);
    return;
  }
  const float diameter = radius * 2.0f;
  if (diameter > rect.Width) {
    radius = rect.Width / 2.0f;
  }
  if (diameter > rect.Height) {
    radius = rect.Height / 2.0f;
  }
  const float d = radius * 2.0f;
  path->AddArc(rect.X, rect.Y, d, d, 180.0f, 90.0f);
  path->AddArc(rect.X + rect.Width - d, rect.Y, d, d, 270.0f, 90.0f);
  path->AddArc(rect.X + rect.Width - d, rect.Y + rect.Height - d, d, d, 0.0f, 90.0f);
  path->AddArc(rect.X, rect.Y + rect.Height - d, d, d, 90.0f, 90.0f);
  path->CloseFigure();
}

bool FillRounded(HDC hdc, const RECT& rect, int radius, COLORREF color, BYTE alpha = 255) {
  if (!g_graphics_ready) {
    HBRUSH brush = CreateSolidBrush(color);
    FillRect(hdc, &rect, brush);
    DeleteObject(brush);
    return true;
  }
  Gdiplus::Graphics graphics(hdc);
  graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
  Gdiplus::GraphicsPath path;
  AddRoundedRect(&path, ToRectF(rect), static_cast<float>(radius));
  Gdiplus::SolidBrush brush(ToGdiColor(color, alpha));
  graphics.FillPath(&brush, &path);
  return true;
}

void StrokeRounded(HDC hdc, const RECT& rect, int radius, COLORREF color, float width,
                   BYTE alpha = 255) {
  if (!g_graphics_ready) {
    HBRUSH brush = CreateSolidBrush(color);
    FrameRect(hdc, &rect, brush);
    DeleteObject(brush);
    return;
  }
  Gdiplus::Graphics graphics(hdc);
  graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
  Gdiplus::GraphicsPath path;
  AddRoundedRect(&path, ToRectF(rect), static_cast<float>(radius));
  Gdiplus::Pen pen(ToGdiColor(color, alpha), width);
  graphics.DrawPath(&pen, &path);
}

void FillRoundedGradient(HDC hdc, const RECT& rect, int radius, COLORREF start, COLORREF end) {
  if (!g_graphics_ready) {
    HBRUSH brush = CreateSolidBrush(start);
    FillRect(hdc, &rect, brush);
    DeleteObject(brush);
    return;
  }
  Gdiplus::Graphics graphics(hdc);
  graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
  Gdiplus::GraphicsPath path;
  AddRoundedRect(&path, ToRectF(rect), static_cast<float>(radius));
  Gdiplus::LinearGradientBrush brush(
      Gdiplus::Point(rect.left, rect.top), Gdiplus::Point(rect.right, rect.bottom),
      ToGdiColor(start), ToGdiColor(end));
  graphics.FillPath(&brush, &path);
}

void FillTopGloss(HDC hdc, const RECT& rect, int radius) {
  if (!g_graphics_ready) {
    return;
  }
  Gdiplus::Graphics graphics(hdc);
  graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
  Gdiplus::GraphicsPath path;
  AddRoundedRect(&path, ToRectF(rect), static_cast<float>(radius));
  graphics.SetClip(&path);

  const Gdiplus::REAL gloss_height = static_cast<Gdiplus::REAL>(rect.bottom - rect.top) * 0.58f;
  Gdiplus::RectF gloss(static_cast<Gdiplus::REAL>(rect.left), static_cast<Gdiplus::REAL>(rect.top),
                       static_cast<Gdiplus::REAL>(rect.right - rect.left), gloss_height);
  Gdiplus::LinearGradientBrush brush(
      Gdiplus::PointF(gloss.X, gloss.Y), Gdiplus::PointF(gloss.X, gloss.Y + gloss_height),
      Gdiplus::Color(90, 255, 255, 255), Gdiplus::Color(0, 255, 255, 255));
  graphics.FillRectangle(&brush, gloss);
  graphics.ResetClip();
}

struct FontSearch {
  bool found = false;
};

int CALLBACK EnumFontCallback(const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM lparam) {
  auto* search = reinterpret_cast<FontSearch*>(lparam);
  search->found = true;
  return 0;
}

bool FontExists(const wchar_t* face) {
  HDC dc = GetDC(nullptr);
  if (dc == nullptr) {
    return false;
  }
  LOGFONTW lf{};
  lf.lfCharSet = DEFAULT_CHARSET;
  wcsncpy_s(lf.lfFaceName, face, _TRUNCATE);
  FontSearch search;
  EnumFontFamiliesExW(dc, &lf, EnumFontCallback, reinterpret_cast<LPARAM>(&search), 0);
  ReleaseDC(nullptr, dc);
  return search.found;
}

const wchar_t* PickFontFace() {
  static const wchar_t* cached = nullptr;
  if (cached == nullptr) {
    if (FontExists(L"Microsoft YaHei")) {
      cached = L"Microsoft YaHei";
    } else if (FontExists(L"SimSun")) {
      cached = L"SimSun";
    } else {
      cached = L"Segoe UI";
    }
  }
  return cached;
}

using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
using GetDpiForSystemFn = UINT(WINAPI*)();

GetDpiForWindowFn LoadGetDpiForWindow() {
  HMODULE user32 = GetModuleHandleW(L"user32.dll");
  if (user32 == nullptr) {
    return nullptr;
  }
  return reinterpret_cast<GetDpiForWindowFn>(GetProcAddress(user32, "GetDpiForWindow"));
}

GetDpiForSystemFn LoadGetDpiForSystem() {
  HMODULE user32 = GetModuleHandleW(L"user32.dll");
  if (user32 == nullptr) {
    return nullptr;
  }
  return reinterpret_cast<GetDpiForSystemFn>(GetProcAddress(user32, "GetDpiForSystem"));
}

bool EnvironmentFlagSet(const wchar_t* name) {
  wchar_t buffer[8]{};
  return GetEnvironmentVariableW(name, buffer, _countof(buffer)) > 0;
}

}  // namespace

void DrawTextLine(HDC hdc, const RECT& rect, HFONT font, COLORREF color, const std::wstring& text,
                  UINT format) {
  RECT target = rect;
  HGDIOBJ old_font = SelectObject(hdc, font);
  const int old_mode = SetBkMode(hdc, TRANSPARENT);
  const COLORREF old_color = SetTextColor(hdc, color);
  DrawTextW(hdc, text.c_str(), -1, &target, format);
  SetTextColor(hdc, old_color);
  SetBkMode(hdc, old_mode);
  SelectObject(hdc, old_font);
}

const Theme& GetTheme() {
  static const Theme theme{
      RGB(0xF2, 0xF6, 0xFF), RGB(0xFD, 0xF3, 0xF9), RGB(0xFF, 0xFF, 0xFF),
      RGB(0xDC, 0xE4, 0xF3), RGB(0x2C, 0x34, 0x44), RGB(0x6D, 0x7A, 0x93),
      RGB(0x8C, 0xA8, 0xFF), RGB(0xFF, 0xA8, 0xC9), RGB(0xFF, 0xFF, 0xFF),
      RGB(0x7C, 0xC7, 0x9B), RGB(0xE5, 0x8A, 0x8A), RGB(0xA9, 0xB4, 0xCA),
      RGB(0xD9, 0x8B, 0x24),
  };
  return theme;
}

bool InitializeTheme() {
  if (g_graphics_ready) {
    return true;
  }
  if (EnvironmentFlagSet(L"RDP_FORCE_SOLID_UI")) {
    return false;
  }
  if (LoadLibraryW(L"gdiplus.dll") == nullptr) {
    return false;
  }
  Gdiplus::GdiplusStartupInput input;
  if (Gdiplus::GdiplusStartup(&g_gdiplus_token, &input, nullptr) != Gdiplus::Ok) {
    g_gdiplus_token = 0;
    return false;
  }
  g_graphics_ready = true;
  return true;
}

void ShutdownTheme() {
  if (g_gdiplus_token != 0) {
    Gdiplus::GdiplusShutdown(g_gdiplus_token);
    g_gdiplus_token = 0;
  }
  g_graphics_ready = false;
}

bool IsThemeGraphicsAvailable() {
  return g_graphics_ready;
}

bool IsHighContrastEnabled() {
  HIGHCONTRASTW hc{};
  hc.cbSize = sizeof(hc);
  if (!SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0)) {
    return false;
  }
  return (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

UINT GetSystemDpi(HWND hwnd) {
  static GetDpiForWindowFn get_dpi_for_window = LoadGetDpiForWindow();
  static GetDpiForSystemFn get_dpi_for_system = LoadGetDpiForSystem();

  if (hwnd != nullptr && get_dpi_for_window != nullptr) {
    const UINT dpi = get_dpi_for_window(hwnd);
    if (dpi != 0) {
      return dpi;
    }
  }
  if (get_dpi_for_system != nullptr) {
    const UINT dpi = get_dpi_for_system();
    if (dpi != 0) {
      return dpi;
    }
  }

  HDC dc = GetDC(hwnd);
  if (dc == nullptr) {
    return 96;
  }
  const int dpi = GetDeviceCaps(dc, LOGPIXELSX);
  ReleaseDC(hwnd, dc);
  return dpi > 0 ? static_cast<UINT>(dpi) : 96U;
}

int ScaleForDpi(int value, UINT dpi) {
  return MulDiv(value, static_cast<int>(dpi), 96);
}

void FitWindowToWorkArea(RECT* window_rect) {
  if (window_rect == nullptr) {
    return;
  }
  RECT work{};
  if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
    return;
  }
  const int work_width = work.right - work.left;
  const int work_height = work.bottom - work.top;
  if (work_width <= 0 || work_height <= 0) {
    return;
  }
  int width = window_rect->right - window_rect->left;
  int height = window_rect->bottom - window_rect->top;
  if (width > work_width) {
    width = work_width;
  }
  if (height > work_height) {
    height = work_height;
  }
  const int left = work.left + (work_width - width) / 2;
  const int top = work.top + (work_height - height) / 2;
  window_rect->left = left;
  window_rect->top = top;
  window_rect->right = left + width;
  window_rect->bottom = top + height;
}

HFONT CreateUiFont(UINT dpi, int point_size, bool bold) {
  const int height = -MulDiv(point_size, static_cast<int>(dpi), 72);
  return CreateFontW(height, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE,
                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                     DEFAULT_PITCH | FF_DONTCARE, PickFontFace());
}

void PaintWindowBackground(HWND, HDC hdc, const RECT& client) {
  if (IsHighContrastEnabled()) {
    FillRect(hdc, &client, GetSysColorBrush(COLOR_WINDOW));
    return;
  }
  if (!g_graphics_ready) {
    HBRUSH brush = CreateSolidBrush(RGB(0xF7, 0xF9, 0xFE));
    FillRect(hdc, &client, brush);
    DeleteObject(brush);
    return;
  }
  Gdiplus::Graphics graphics(hdc);
  Gdiplus::LinearGradientBrush brush(
      Gdiplus::Point(client.left, client.top), Gdiplus::Point(client.right, client.bottom),
      ToGdiColor(GetTheme().background_top), ToGdiColor(GetTheme().background_bottom));
  graphics.FillRectangle(&brush, client.left, client.top, client.right - client.left,
                         client.bottom - client.top);
}

void FillControlBackground(HWND parent, HWND child, HDC hdc, const RECT& rect) {
  if (IsHighContrastEnabled()) {
    FillRect(hdc, &rect, GetSysColorBrush(COLOR_WINDOW));
    return;
  }
  if (!g_graphics_ready) {
    HBRUSH brush = CreateSolidBrush(RGB(0xF7, 0xF9, 0xFE));
    FillRect(hdc, &rect, brush);
    DeleteObject(brush);
    return;
  }

  RECT parent_client{};
  GetClientRect(parent, &parent_client);
  RECT child_rect{};
  GetWindowRect(child, &child_rect);
  MapWindowPoints(HWND_DESKTOP, parent, reinterpret_cast<POINT*>(&child_rect), 2);

  Gdiplus::Graphics graphics(hdc);
  Gdiplus::LinearGradientBrush brush(
      Gdiplus::Point(parent_client.left - child_rect.left, parent_client.top - child_rect.top),
      Gdiplus::Point(parent_client.right - child_rect.left, parent_client.bottom - child_rect.top),
      ToGdiColor(GetTheme().background_top), ToGdiColor(GetTheme().background_bottom));
  graphics.FillRectangle(&brush, rect.left, rect.top, rect.right - rect.left,
                         rect.bottom - rect.top);
}

void DrawInputFrame(HDC hdc, const RECT& rect, int radius, bool focused, bool enabled) {
  const Theme& theme = GetTheme();
  if (IsHighContrastEnabled()) {
    FillRounded(hdc, rect, radius, GetSysColor(COLOR_WINDOW));
    StrokeRounded(hdc, rect, radius, GetSysColor(COLOR_WINDOWTEXT), focused ? 2.0f : 1.0f);
    return;
  }
  const COLORREF fill = enabled ? theme.surface : RGB(0xF0, 0xF2, 0xF7);
  FillRounded(hdc, rect, radius, fill);
  FillTopGloss(hdc, rect, radius);
  StrokeRounded(hdc, rect, radius, focused ? theme.primary_start : theme.border,
                focused ? 2.0f : 1.0f);
}

void DrawGlossButton(HDC hdc, const RECT& rect, const wchar_t* text, HFONT font, bool primary,
                     bool pressed, bool enabled, bool focused) {
  const Theme& theme = GetTheme();
  const int radius = (rect.bottom - rect.top) / 2;
  const bool high_contrast = IsHighContrastEnabled();

  COLORREF text_color = primary ? theme.primary_text : RGB(0x5C, 0x68, 0x80);
  COLORREF border_color = primary ? RGB(0xFF, 0xFF, 0xFF) : theme.border;

  if (high_contrast) {
    FillRounded(hdc, rect, radius, GetSysColor(COLOR_BTNFACE));
    StrokeRounded(hdc, rect, radius, GetSysColor(COLOR_WINDOWTEXT), 1.0f);
    text_color = GetSysColor(COLOR_BTNTEXT);
  } else if (!enabled) {
    FillRounded(hdc, rect, radius, RGB(0xE9, 0xED, 0xF5));
    StrokeRounded(hdc, rect, radius, theme.border, 1.0f);
    text_color = theme.idle;
  } else if (primary) {
    COLORREF start = pressed ? Darken(theme.primary_start, 0.88) : theme.primary_start;
    COLORREF end = pressed ? Darken(theme.primary_end, 0.88) : theme.primary_end;
    FillRoundedGradient(hdc, rect, radius, start, end);
    FillTopGloss(hdc, rect, radius);
    StrokeRounded(hdc, rect, radius, border_color, 1.0f, 70);
  } else {
    FillRounded(hdc, rect, radius, pressed ? RGB(0xF0, 0xF3, 0xF9) : theme.surface);
    FillTopGloss(hdc, rect, radius);
    StrokeRounded(hdc, rect, radius, theme.border, 1.0f);
  }

  DrawTextLine(hdc, rect, font, text_color, text, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

  if (focused) {
    RECT focus = rect;
    InflateRect(&focus, -3, -3);
    DrawFocusRect(hdc, &focus);
  }
}

void DrawCheckBox(HDC hdc, const RECT& rect, const wchar_t* text, HFONT font, bool checked,
                  bool enabled, bool focused) {
  const Theme& theme = GetTheme();
  const bool high_contrast = IsHighContrastEnabled();
  const int box_size = (rect.bottom - rect.top) > 30 ? 18 : 16;
  RECT box{rect.left, rect.top + ((rect.bottom - rect.top) - box_size) / 2,
           rect.left + box_size, rect.top + ((rect.bottom - rect.top) + box_size) / 2};

  if (high_contrast) {
    FillRounded(hdc, box, 4, GetSysColor(COLOR_WINDOW));
    StrokeRounded(hdc, box, 4, GetSysColor(COLOR_WINDOWTEXT), 1.0f);
  } else if (checked) {
    FillRoundedGradient(hdc, box, 4, theme.primary_start, theme.primary_end);
    StrokeRounded(hdc, box, 4, theme.primary_start, 1.0f);
  } else {
    FillRounded(hdc, box, 4, enabled ? theme.surface : RGB(0xF0, 0xF2, 0xF7));
    StrokeRounded(hdc, box, 4, theme.border, 1.0f);
  }

  if (checked && g_graphics_ready) {
    Gdiplus::Graphics graphics(hdc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::Pen pen(ToGdiColor(high_contrast ? GetSysColor(COLOR_WINDOWTEXT) : RGB(0xFF, 0xFF, 0xFF)),
                     2.0f);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    const float x = static_cast<float>(box.left);
    const float y = static_cast<float>(box.top);
    const float s = static_cast<float>(box_size);
    graphics.DrawLine(&pen, x + s * 0.24f, y + s * 0.52f, x + s * 0.43f, y + s * 0.72f);
    graphics.DrawLine(&pen, x + s * 0.43f, y + s * 0.72f, x + s * 0.78f, y + s * 0.30f);
  } else if (checked) {
    const COLORREF mark_color =
        high_contrast ? GetSysColor(COLOR_WINDOWTEXT) : RGB(0xFF, 0xFF, 0xFF);
    HPEN pen = CreatePen(PS_SOLID, 2, mark_color);
    HGDIOBJ old_pen = SelectObject(hdc, pen);
    MoveToEx(hdc, box.left + box_size * 24 / 100, box.top + box_size * 52 / 100, nullptr);
    LineTo(hdc, box.left + box_size * 43 / 100, box.top + box_size * 72 / 100);
    LineTo(hdc, box.left + box_size * 78 / 100, box.top + box_size * 30 / 100);
    SelectObject(hdc, old_pen);
    DeleteObject(pen);
  }

  RECT label{box.right + 10, rect.top, rect.right, rect.bottom};
  const COLORREF text_color =
      high_contrast ? GetSysColor(COLOR_WINDOWTEXT) : (enabled ? theme.text : theme.idle);
  DrawTextLine(hdc, label, font, text_color, text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

  if (focused) {
    DrawFocusRect(hdc, &rect);
  }
}

void DrawViewerPanel(HDC hdc, const RECT& rect, HFONT font, const wchar_t* text) {
  const Theme& theme = GetTheme();
  if (IsHighContrastEnabled()) {
    FillRounded(hdc, rect, 10, GetSysColor(COLOR_WINDOW));
    StrokeRounded(hdc, rect, 10, GetSysColor(COLOR_WINDOWTEXT), 1.0f);
    DrawTextLine(hdc, rect, font, GetSysColor(COLOR_WINDOWTEXT), text,
                 DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    return;
  }

  if (g_graphics_ready) {
    for (int i = 3; i >= 1; --i) {
      RECT shadow = rect;
      OffsetRect(&shadow, 0, i);
      FillRounded(hdc, shadow, 10, RGB(92, 112, 170), static_cast<BYTE>(6 + (3 - i) * 4));
    }
  }
  FillRoundedGradient(hdc, rect, 10, theme.surface, RGB(0xF5, 0xF8, 0xFE));
  FillTopGloss(hdc, rect, 10);
  StrokeRounded(hdc, rect, 10, theme.border, 1.0f);
  DrawTextLine(hdc, rect, font, RGB(0xA3, 0xAD, 0xC2), text,
               DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

void DrawInfoPanel(HDC hdc, const RECT& rect, HFONT font, const std::wstring& text) {
  const Theme& theme = GetTheme();
  if (IsHighContrastEnabled()) {
    FillRounded(hdc, rect, 10, GetSysColor(COLOR_WINDOW));
    StrokeRounded(hdc, rect, 10, GetSysColor(COLOR_WINDOWTEXT), 1.0f);
    RECT inner = rect;
    InflateRect(&inner, -16, -14);
    DrawTextLine(hdc, inner, font, GetSysColor(COLOR_WINDOWTEXT), text,
                 DT_LEFT | DT_TOP | DT_WORDBREAK);
    return;
  }
  FillRounded(hdc, rect, 10, theme.surface);
  FillTopGloss(hdc, rect, 10);
  StrokeRounded(hdc, rect, 10, theme.border, 1.0f);

  RECT inner = rect;
  InflateRect(&inner, -16, -14);
  DrawTextLine(hdc, inner, font, theme.text_muted, text, DT_LEFT | DT_TOP | DT_WORDBREAK);
}

void DrawStatusBar(HDC hdc, const RECT& rect, HFONT font, COLORREF dot_color,
                   const std::wstring& text) {
  const Theme& theme = GetTheme();
  const bool high_contrast = IsHighContrastEnabled();
  const COLORREF text_color = high_contrast ? GetSysColor(COLOR_WINDOWTEXT) : theme.text_muted;

  RECT line{rect.left, rect.top, rect.right, rect.top + 1};
  DrawSeparator(hdc, line);

  const int center_y = rect.top + (rect.bottom - rect.top) / 2;
  const int radius = 4;
  if (g_graphics_ready) {
    Gdiplus::Graphics graphics(hdc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::SolidBrush brush(ToGdiColor(dot_color));
    graphics.FillEllipse(&brush, rect.left, center_y - radius, radius * 2, radius * 2);
  } else {
    HBRUSH brush = CreateSolidBrush(dot_color);
    HGDIOBJ old_brush = SelectObject(hdc, brush);
    HGDIOBJ old_pen = SelectObject(hdc, GetStockObject(NULL_PEN));
    Ellipse(hdc, rect.left, center_y - radius, rect.left + radius * 2, center_y + radius);
    SelectObject(hdc, old_pen);
    SelectObject(hdc, old_brush);
    DeleteObject(brush);
  }

  RECT label{rect.left + 14, rect.top, rect.right, rect.bottom};
  DrawTextLine(hdc, label, font, text_color, text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
}

void DrawSeparator(HDC hdc, const RECT& rect) {
  const COLORREF color = IsHighContrastEnabled() ? GetSysColor(COLOR_WINDOWTEXT) : GetTheme().border;
  HBRUSH brush = CreateSolidBrush(color);
  FillRect(hdc, &rect, brush);
  DeleteObject(brush);
}

}  // namespace rdp::ui
