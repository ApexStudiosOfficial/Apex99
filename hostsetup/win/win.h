/*
 * win.h - the parts of the Windows API that SETUP-WINDOWS.EXE uses, declared here because ApexOS
 * is built without the Windows SDK (Milestone 32). x64 only: one calling convention.
 */
#ifndef HS_WIN_H
#define HS_WIN_H

typedef unsigned char BYTE;
typedef unsigned short WORD, WCHAR;
typedef unsigned int DWORD, UINT;
typedef int BOOL, INT;
typedef long LONG;
typedef long long LONGLONG;
typedef unsigned long long ULONGLONG, UINT_PTR, ULONG_PTR, SIZE_T, WPARAM;
typedef long long LONG_PTR, LPARAM, LRESULT, INT_PTR;
typedef void *HANDLE, *HWND, *HINSTANCE, *HMODULE, *HDC, *HFONT, *HBRUSH, *HGDIOBJ, *HICON, *HCURSOR, *HMENU, *HPEN, *LPVOID;
typedef const WCHAR *LPCWSTR;
typedef WCHAR *LPWSTR;
typedef union { struct { DWORD LowPart; LONG HighPart; } u; LONGLONG QuadPart; } LARGE_INTEGER;
typedef struct { LONG left, top, right, bottom; } RECT;
typedef struct { LONG x, y; } POINT;
typedef struct { HWND hwnd; UINT message; WPARAM wParam; LPARAM lParam; DWORD time; POINT pt; DWORD priv; } MSG;
typedef LRESULT (*WNDPROC)(HWND, UINT, WPARAM, LPARAM);
typedef struct {
    UINT cbSize, style; WNDPROC lpfnWndProc; int cbClsExtra, cbWndExtra; HINSTANCE hInstance;
    HICON hIcon; HCURSOR hCursor; HBRUSH hbrBackground; LPCWSTR lpszMenuName, lpszClassName; HICON hIconSm;
} WNDCLASSEXW;
typedef struct { HDC hdc; BOOL fErase; RECT rcPaint; BOOL fRestore, fIncUpdate; BYTE rgbReserved[32]; } PAINTSTRUCT;
typedef struct {
    DWORD biSize; LONG biWidth, biHeight; WORD biPlanes, biBitCount; DWORD biCompression, biSizeImage;
    LONG biXPelsPerMeter, biYPelsPerMeter; DWORD biClrUsed, biClrImportant;
} BITMAPINFOHEADER;
typedef struct { BITMAPINFOHEADER bmiHeader; DWORD bmiColors[1]; } BITMAPINFO;
typedef struct {
    UINT CtlType, CtlID, itemID, itemAction, itemState; HWND hwndItem; HDC hDC; RECT rcItem; ULONG_PTR itemData;
} DRAWITEMSTRUCT;
typedef struct {
    DWORD lStructSize; HWND hwndOwner; HINSTANCE hInstance; LPCWSTR lpstrFilter; LPWSTR lpstrCustomFilter;
    DWORD nMaxCustFilter, nFilterIndex; LPWSTR lpstrFile; DWORD nMaxFile; LPWSTR lpstrFileTitle; DWORD nMaxFileTitle;
    LPCWSTR lpstrInitialDir, lpstrTitle; DWORD Flags; WORD nFileOffset, nFileExtension; LPCWSTR lpstrDefExt;
    LPARAM lCustData; void *lpfnHook; LPCWSTR lpTemplateName; void *pvReserved; DWORD dwReserved, FlagsEx;
} OPENFILENAMEW;
typedef struct {
    DWORD cb; LPWSTR lpReserved, lpDesktop, lpTitle; DWORD dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars,
    dwFillAttribute, dwFlags; WORD wShowWindow, cbReserved2; BYTE *lpReserved2; HANDLE hStdInput, hStdOutput, hStdError;
} STARTUPINFOW;
typedef struct { HANDLE hProcess, hThread; DWORD dwProcessId, dwThreadId; } PROCESS_INFORMATION;
typedef struct { DWORD LowPart; LONG HighPart; } LUID;
typedef struct { DWORD PrivilegeCount; LUID Luid; DWORD Attributes; } TOKEN_PRIVILEGES;

#define WINAPI
#define DECL __declspec(dllimport)
#define TRUE 1
#define FALSE 0
#define NULL ((void *)0)
#define INVALID_HANDLE_VALUE ((HANDLE)(LONG_PTR)-1)
#define MAX_PATH 260

/* kernel32 */
DECL HMODULE GetModuleHandleW(LPCWSTR);
DECL DWORD GetModuleFileNameW(HMODULE, LPWSTR, DWORD);
DECL HANDLE CreateFileW(LPCWSTR, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
DECL BOOL ReadFile(HANDLE, void *, DWORD, DWORD *, void *);
DECL BOOL WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
DECL BOOL FlushFileBuffers(HANDLE);
DECL BOOL CloseHandle(HANDLE);
DECL BOOL SetFilePointerEx(HANDLE, LARGE_INTEGER, LARGE_INTEGER *, DWORD);
DECL BOOL GetFileSizeEx(HANDLE, LARGE_INTEGER *);
DECL BOOL DeviceIoControl(HANDLE, DWORD, void *, DWORD, void *, DWORD, DWORD *, void *);
DECL UINT GetDriveTypeW(LPCWSTR);
DECL DWORD GetLogicalDrives(void);
DECL BOOL GetDiskFreeSpaceExW(LPCWSTR, ULONGLONG *, ULONGLONG *, ULONGLONG *);
DECL BOOL CreateDirectoryW(LPCWSTR, void *);
DECL BOOL DeleteFileW(LPCWSTR);
DECL BOOL RemoveDirectoryW(LPCWSTR);
DECL DWORD GetFileAttributesW(LPCWSTR);
DECL LPVOID VirtualAlloc(LPVOID, SIZE_T, DWORD, DWORD);
DECL BOOL VirtualFree(LPVOID, SIZE_T, DWORD);
DECL DWORD GetLastError(void);
DECL void ExitProcess(UINT);
DECL HANDLE CreateThread(void *, SIZE_T, DWORD (*)(void *), void *, DWORD, DWORD *);
DECL HMODULE LoadLibraryW(LPCWSTR);
DECL void *GetProcAddress(HMODULE, const char *);
DECL int MulDiv(int, int, int);
DECL UINT GetSystemDirectoryW(LPWSTR, UINT);
DECL DWORD GetTempPathW(DWORD, LPWSTR);
DECL BOOL CreateProcessW(LPCWSTR, LPWSTR, void *, void *, BOOL, DWORD, void *, LPCWSTR, STARTUPINFOW *, PROCESS_INFORMATION *);
DECL DWORD WaitForSingleObject(HANDLE, DWORD);
DECL BOOL GetExitCodeProcess(HANDLE, DWORD *);
DECL HANDLE GetCurrentProcess(void);
DECL void Sleep(DWORD);

/* user32 */
DECL WORD RegisterClassExW(const WNDCLASSEXW *);
DECL HWND CreateWindowExW(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, void *);
DECL LRESULT DefWindowProcW(HWND, UINT, WPARAM, LPARAM);
DECL BOOL ShowWindow(HWND, int);
DECL BOOL UpdateWindow(HWND);
DECL BOOL GetMessageW(MSG *, HWND, UINT, UINT);
DECL BOOL IsDialogMessageW(HWND, MSG *);
DECL BOOL TranslateMessage(const MSG *);
DECL LRESULT DispatchMessageW(const MSG *);
DECL void PostQuitMessage(int);
DECL BOOL PostMessageW(HWND, UINT, WPARAM, LPARAM);
DECL LRESULT SendMessageW(HWND, UINT, WPARAM, LPARAM);
DECL int MessageBoxW(HWND, LPCWSTR, LPCWSTR, UINT);
DECL BOOL SetWindowTextW(HWND, LPCWSTR);
DECL BOOL EnableWindow(HWND, BOOL);
DECL HCURSOR LoadCursorW(HINSTANCE, LPCWSTR);
DECL HDC BeginPaint(HWND, PAINTSTRUCT *);
DECL BOOL EndPaint(HWND, const PAINTSTRUCT *);
DECL BOOL InvalidateRect(HWND, const RECT *, BOOL);
DECL BOOL GetClientRect(HWND, RECT *);
DECL BOOL AdjustWindowRectEx(RECT *, DWORD, BOOL, DWORD);
DECL HDC GetDC(HWND);
DECL int ReleaseDC(HWND, HDC);
DECL BOOL DestroyWindow(HWND);
DECL int GetSystemMetrics(int);
DECL BOOL ExitWindowsEx(UINT, DWORD);
DECL int FillRect(HDC, const RECT *, HBRUSH);
DECL int DrawTextW(HDC, LPCWSTR, int, RECT *, UINT);
DECL HWND GetDlgItem(HWND, int);
DECL BOOL SetFocus(HWND);

/* gdi32 */
DECL HFONT CreateFontW(int, int, int, int, int, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, LPCWSTR);
DECL HGDIOBJ SelectObject(HDC, HGDIOBJ);
DECL BOOL DeleteObject(HGDIOBJ);
DECL HBRUSH CreateSolidBrush(DWORD);
DECL int SetBkMode(HDC, int);
DECL DWORD SetTextColor(HDC, DWORD);
DECL DWORD SetBkColor(HDC, DWORD);
DECL int GetDeviceCaps(HDC, int);
DECL int StretchDIBits(HDC, int, int, int, int, int, int, int, int, const void *, const BITMAPINFO *, UINT, DWORD);

/* comdlg32 */
DECL BOOL GetOpenFileNameW(OPENFILENAMEW *);

#define RGB(r, g, b) ((DWORD)((r) | ((g) << 8) | ((b) << 16)))
#define LOWORD(l) ((WORD)((ULONG_PTR)(l) & 0xFFFF))
#define HIWORD(l) ((WORD)(((ULONG_PTR)(l) >> 16) & 0xFFFF))

#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define FILE_SHARE_READ 1
#define FILE_SHARE_WRITE 2
#define OPEN_EXISTING 3
#define CREATE_ALWAYS 2
#define FILE_ATTRIBUTE_NORMAL 0x80
#define INVALID_FILE_ATTRIBUTES 0xFFFFFFFFu
#define DRIVE_CDROM 5
#define MEM_COMMIT 0x1000
#define MEM_RESERVE 0x2000
#define MEM_RELEASE 0x8000
#define PAGE_READWRITE 4
#define INFINITE 0xFFFFFFFFu
#define CREATE_NO_WINDOW 0x08000000
#define STARTF_USESHOWWINDOW 1

#define WS_OVERLAPPED 0
#define WS_CAPTION 0x00C00000
#define WS_SYSMENU 0x00080000
#define WS_MINIMIZEBOX 0x00020000
#define WS_CHILD 0x40000000
#define WS_VISIBLE 0x10000000
#define WS_TABSTOP 0x00010000
#define WS_GROUP 0x00020000
#define WS_DISABLED 0x08000000
#define BS_PUSHBUTTON 0
#define BS_DEFPUSHBUTTON 1
#define BS_AUTOCHECKBOX 3
#define BS_AUTORADIOBUTTON 9
#define BS_MULTILINE 0x2000
#define SS_LEFT 0
#define SS_OWNERDRAW 0x0D
#define SS_NOPREFIX 0x80
#define BM_GETCHECK 0xF0
#define BM_SETCHECK 0xF1
#define BST_CHECKED 1
#define CW_USEDEFAULT ((int)0x80000000)
#define SW_SHOW 5
#define SW_HIDE 0
#define SW_SHOWNORMAL 1
#define WM_CREATE 1
#define WM_DESTROY 2
#define WM_PAINT 0x0F
#define WM_CLOSE 0x10
#define WM_SETFONT 0x30
#define WM_DRAWITEM 0x2B
#define WM_COMMAND 0x111
#define WM_CTLCOLORSTATIC 0x138
#define WM_CTLCOLORBTN 0x135
#define WM_APP 0x8000
#define BN_CLICKED 0
#define IDC_ARROW ((LPCWSTR)32512)
#define MB_OK 0
#define MB_ICONERROR 0x10
#define MB_ICONWARNING 0x30
#define MB_YESNO 4
#define IDYES 6
#define TRANSPARENT 1
#define LOGPIXELSY 90
#define DT_LEFT 0
#define DT_WORDBREAK 0x10
#define DT_NOPREFIX 0x800
#define DT_SINGLELINE 0x20
#define DT_VCENTER 4
#define DT_END_ELLIPSIS 0x8000
#define DIB_RGB_COLORS 0
#define SRCCOPY 0x00CC0020
#define FW_NORMAL 400
#define FW_SEMIBOLD 600
#define DEFAULT_CHARSET 1
#define CLEARTYPE_QUALITY 5
#define OFN_FILEMUSTEXIST 0x1000
#define OFN_PATHMUSTEXIST 0x800
#define OFN_HIDEREADONLY 4
#define EWX_REBOOT 2
#define SM_CXSCREEN 0
#define SM_CYSCREEN 1
#define TOKEN_ADJUST_PRIVILEGES 0x20
#define TOKEN_QUERY 8
#define SE_PRIVILEGE_ENABLED 2
#define ERROR_INVALID_FUNCTION 1

#endif
