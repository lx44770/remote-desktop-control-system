#pragma once

#include <windows.h>

#include <string>

namespace rdp::ui {

struct Theme {
  COLORREF background_top;
  COLORREF background_bottom;
  COLORREF surface;
  COLORREF border;
  COLORREF text;
  COLORREF text_muted;
  COLORREF primary_start;
  COLORREF primary_end;
  COLORREF primary_text;
  COLORREF success;
  COLORREF error;
  COLORREF idle;
  COLORREF warning;
};

const Theme& GetTheme();

// GDI+ 延迟加载初始化；失败时界面回退纯色。
bool InitializeTheme();
void ShutdownTheme();
bool IsThemeGraphicsAvailable();
bool IsHighContrastEnabled();

UINT GetSystemDpi(HWND hwnd);
int ScaleForDpi(int value, UINT dpi);
HFONT CreateUiFont(UINT dpi, int point_size, bool bold);
// 将窗口矩形限制在主显示器工作区内并居中
void FitWindowToWorkArea(RECT* window_rect);

void PaintWindowBackground(HWND hwnd, HDC hdc, const RECT& client);
void FillControlBackground(HWND parent, HWND child, HDC hdc, const RECT& rect);
void DrawTextLine(HDC hdc, const RECT& rect, HFONT font, COLORREF color, const std::wstring& text,
                  UINT format);
void DrawInputFrame(HDC hdc, const RECT& rect, int radius, bool focused, bool enabled);
void DrawGlossButton(HDC hdc, const RECT& rect, const wchar_t* text, HFONT font, bool primary,
                     bool pressed, bool enabled, bool focused);
void DrawCheckBox(HDC hdc, const RECT& rect, const wchar_t* text, HFONT font, bool checked,
                  bool enabled, bool focused);
void DrawViewerPanel(HDC hdc, const RECT& rect, HFONT font, const wchar_t* text);
void DrawInfoPanel(HDC hdc, const RECT& rect, HFONT font, const std::wstring& text);
void DrawStatusBar(HDC hdc, const RECT& rect, HFONT font, COLORREF dot_color,
                   const std::wstring& text);
void DrawSeparator(HDC hdc, const RECT& rect);

}  // namespace rdp::ui
