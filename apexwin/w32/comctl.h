/* comctl.h - shared by the comctl32 files */
#pragma once
#include "w32.h"

typedef PVOID HIMAGELIST;
#ifndef CLR_NONE
#define CLR_NONE 0xFFFFFFFFu
#define CLR_DEFAULT 0xFF000000u
#endif
#define LPSTR_TEXTCALLBACK ((PVOID)(LONG_PTR)-1)
#define I_IMAGECALLBACK (-1)
#define NM_CLICK (-2)
#define NM_DBLCLK (-3)
#define NM_RETURN (-4)
#define NM_RCLICK (-5)
#define NM_RDBLCLK (-6)
#define NM_SETFOCUS (-7)
#define NM_KILLFOCUS (-8)
#define NM_CUSTOMDRAW (-12)

HWND WINAPI user32_CreateWindowExW(DWORD Ex, LPCWSTR Class, LPCWSTR Title, DWORD Style, int x, int y, int cx, int cy, HWND Parent, HMENU Menu, HINSTANCE Inst, LPVOID Param);
BOOL WINAPI user32_DestroyWindow(HWND h);
BOOL WINAPI user32_GetClientRect(HWND h, LPRECT r);
BOOL WINAPI user32_GetWindowRect(HWND h, LPRECT r);
BOOL WINAPI user32_ScreenToClient(HWND h, LPPOINT p);
BOOL WINAPI user32_ClientToScreen(HWND h, LPPOINT p);
BOOL WINAPI user32_GetCursorPos(LPPOINT p);
HWND WINAPI user32_GetDlgItem(HWND h, int Id);
HANDLE WINAPI user32_GetPropW(HWND h, LPCWSTR Name);
BOOL WINAPI user32_SetPropW(HWND h, LPCWSTR Name, HANDLE Data);
HANDLE WINAPI user32_RemovePropW(HWND h, LPCWSTR Name);
LONG WINAPI user32_SetWindowLongW(HWND h, int i, LONG v);
#ifdef __x86_64__
LONG_PTR WINAPI user32_SetWindowLongPtrW(HWND h, int i, LONG_PTR v);
#else
#define user32_SetWindowLongPtrW user32_SetWindowLongW
#endif
LRESULT WINAPI user32_DefWindowProcW(HWND h, UINT Msg, WPARAM wp, LPARAM lp);
LRESULT WINAPI user32_CallWindowProcW(WNDPROC p, HWND h, UINT Msg, WPARAM wp, LPARAM lp);
int WINAPI user32_SetScrollInfo(HWND h, int Bar, const SCROLLINFO *in, BOOL Redraw);
BOOL WINAPI user32_GetScrollInfo(HWND h, int Bar, SCROLLINFO *out);
BOOL WINAPI user32_ShowWindow(HWND h, int Cmd);
BOOL WINAPI user32_SetWindowPos(HWND h, HWND After, int x, int y, int cx, int cy, UINT Flags);
BOOL WINAPI user32_MoveWindow(HWND h, int x, int y, int cx, int cy, BOOL Repaint);
BOOL WINAPI user32_EnableWindow(HWND h, BOOL Enable);
BOOL WINAPI user32_PostMessageW(HWND h, UINT Msg, WPARAM wp, LPARAM lp);
int WINAPI user32_GetSystemMetrics(int i);
BOOL WINAPI user32_UpdateWindow(HWND h);
int WINAPI user32_GetDlgCtrlID(HWND h);
BOOL WINAPI gdi32_Polygon(HDC dc, const POINT *p, int n);
BOOL WINAPI gdi32_Rectangle(HDC dc, int a, int b, int c, int d);
BOOL WINAPI gdi32_GetTextExtentPoint32W(HDC dc, LPCWSTR s, int n, LPSIZE sz);
int WINAPI gdi32_GetDIBits(HDC dc, HBITMAP bm, UINT start, UINT lines, PVOID bits, BITMAPINFO *bi, UINT usage);
int WINAPI gdi32_IntersectClipRect(HDC dc, int l, int t, int r, int b);
int WINAPI gdi32_SaveDC(HDC dc);
BOOL WINAPI gdi32_RestoreDC(HDC dc, int n);
#define W32ReleaseCapture() W32SetCapture(NULL)

HFONT CcFont(PW32_WND w);
RECT CcClient(PW32_WND w);
PVOID CcData(PW32_WND w, ULONG Size);
VOID CcFreeData(PW32_WND w);
VOID CcFill(HDC dc, RECT r, COLORREF c);
VOID CcFrame(HDC dc, RECT r, COLORREF c);
VOID CcLine(HDC dc, LONG x0, LONG y0, LONG x1, LONG y1, COLORREF c);
VOID CcText(HDC dc, LPCWSTR s, RECT r, UINT Fmt);
BOOLEAN CcParentUnicode(PW32_WND w);
LRESULT CcNotify(PW32_WND w, int Code, NMHDR *nm);
LRESULT CcNotifySimple(PW32_WND w, int Code);
PWCHAR CcDupW(LPCWSTR s);
PWCHAR CcDupA(LPCSTR s);
PWCHAR CcDupText(PVOID s, BOOLEAN Ansi);
VOID CcFreeText(PWCHAR s);
VOID CcGiveText(LPCWSTR s, PVOID Out, int Max, BOOLEAN Ansi);
LONG CcFontHeight(PW32_WND w);
LONG CcTextWidth(HDC dc, LPCWSTR s);
VOID CcArrow(HDC dc, LONG cx, LONG cy, int Dir, LONG Size, COLORREF c);
BOOL CcImlDraw(HIMAGELIST h, int i, HDC dc, int x, int y, int cx, int cy, COLORREF Bk, COLORREF Fg, UINT Style);
BOOL WINAPI comctl32_ImageList_GetIconSize(HIMAGELIST h, int *cx, int *cy);
int WINAPI comctl32_ImageList_GetImageCount(HIMAGELIST h);
HIMAGELIST WINAPI comctl32_ImageList_Create(int cx, int cy, UINT Flags, int Initial, int Grow);
int WINAPI comctl32_ImageList_Add(HIMAGELIST h, HBITMAP bm, HBITMAP mask);
int WINAPI comctl32_ImageList_AddMasked(HIMAGELIST h, HBITMAP bm, COLORREF key);
#ifndef SIF_RANGE
#define SIF_RANGE 1
#define SIF_PAGE 2
#define SIF_POS 4
#endif
HWND WINAPI user32_SetParent(HWND h, HWND np);
