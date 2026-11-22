/* hello.c - a Win32 test program for ApexOS: menus, accelerators, GDI, timers, input, dialogs */
#include <windows.h>
#include "resource.h"

static HINSTANCE Inst;
static int BallX = 60, BallY = 60, Dx = 3, Dy = 2, Paused;
static COLORREF BallColor = RGB(220, 40, 40);
static POINT Dots[64];
static int DotCount;
static char Status[128] = "Click to drop dots, arrows move the ball.";
static char FormName[64] = "Nobody";

static INT_PTR CALLBACK AboutProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_INITDIALOG) return TRUE;
    if (m == WM_COMMAND && (LOWORD(w) == IDOK || LOWORD(w) == IDCANCEL)) { EndDialog(h, LOWORD(w)); return TRUE; }
    return FALSE;
}

static INT_PTR CALLBACK FormProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    static const char *fruit[] = { "Apple", "Banana", "Cherry", "Date", "Elderberry", "Fig", "Grape" };
    switch (m) {
    case WM_INITDIALOG:
        SetDlgItemTextA(h, IDC_NAME, FormName);
        CheckRadioButton(h, IDC_RADIO1, IDC_RADIO2, IDC_RADIO1);
        for (int i = 0; i < 7; i++) {
            SendDlgItemMessageA(h, IDC_LIST, LB_ADDSTRING, 0, (LPARAM)fruit[i]);
            SendDlgItemMessageA(h, IDC_COMBO, CB_ADDSTRING, 0, (LPARAM)fruit[i]);
        }
        SendDlgItemMessageA(h, IDC_COMBO, CB_SETCURSEL, 2, 0);
        SetDlgItemTextA(h, IDC_NOTES, "Line one\r\nLine two\r\nType here.");
        return TRUE;
    case WM_COMMAND:
        if (LOWORD(w) == IDOK) {
            GetDlgItemTextA(h, IDC_NAME, FormName, sizeof(FormName));
            int sel = (int)SendDlgItemMessageA(h, IDC_COMBO, CB_GETCURSEL, 0, 0);
            char fruitName[32] = "";
            if (sel >= 0) SendDlgItemMessageA(h, IDC_COMBO, CB_GETLBTEXT, sel, (LPARAM)fruitName);
            wsprintfA(Status, "Form: %s likes %s, %s, %s.", FormName, fruitName,
                      IsDlgButtonChecked(h, IDC_CHECK) ? "remembered" : "not remembered",
                      IsDlgButtonChecked(h, IDC_RADIO2) ? "large" : "small");
            EndDialog(h, IDOK);
            return TRUE;
        }
        if (LOWORD(w) == IDCANCEL) { EndDialog(h, IDCANCEL); return TRUE; }
        if (LOWORD(w) == IDC_LIST && HIWORD(w) == LBN_DBLCLK) {
            char t[32];
            int i = (int)SendDlgItemMessageA(h, IDC_LIST, LB_GETCURSEL, 0, 0);
            SendDlgItemMessageA(h, IDC_LIST, LB_GETTEXT, i, (LPARAM)t);
            MessageBoxA(h, t, "You picked", MB_OK | MB_ICONINFORMATION);
        }
        break;
    }
    return FALSE;
}

static void Paint(HWND h, HDC dc)
{
    RECT r;
    GetClientRect(h, &r);
    /* a gradient-ish background with bands */
    for (int y = 0; y < r.bottom; y += 8) {
        HBRUSH b = CreateSolidBrush(RGB(230 - y / 8 % 30, 240, 255 - y / 16 % 40));
        RECT band = { 0, y, r.right, y + 8 };
        FillRect(dc, &band, b);
        DeleteObject(b);
    }
    /* shapes */
    HPEN pen = CreatePen(PS_SOLID, 3, RGB(0, 100, 0));
    HBRUSH hatch = CreateHatchBrush(HS_DIAGCROSS, RGB(0, 150, 0));
    HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, hatch);
    Rectangle(dc, 20, r.bottom - 120, 140, r.bottom - 40);
    SelectObject(dc, GetStockObject(LTGRAY_BRUSH));
    RoundRect(dc, 160, r.bottom - 120, 280, r.bottom - 40, 30, 30);
    POINT tri[3] = { { 300, r.bottom - 40 }, { 360, r.bottom - 120 }, { 420, r.bottom - 40 } };
    SelectObject(dc, GetStockObject(WHITE_BRUSH));
    Polygon(dc, tri, 3);
    Pie(dc, 440, r.bottom - 120, 520, r.bottom - 40, 520, r.bottom - 80, 480, r.bottom - 120);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(pen);
    DeleteObject(hatch);
    /* dots */
    for (int i = 0; i < DotCount; i++) {
        HBRUSH b = CreateSolidBrush(RGB(i * 37 % 255, 80, 200));
        HGDIOBJ o = SelectObject(dc, b);
        Ellipse(dc, Dots[i].x - 6, Dots[i].y - 6, Dots[i].x + 6, Dots[i].y + 6);
        SelectObject(dc, o);
        DeleteObject(b);
    }
    /* the ball */
    HBRUSH ball = CreateSolidBrush(BallColor);
    ob = SelectObject(dc, ball);
    Ellipse(dc, BallX - 15, BallY - 15, BallX + 15, BallY + 15);
    SelectObject(dc, ob);
    DeleteObject(ball);
    /* text */
    HFONT f = CreateFontA(-20, 0, 0, 0, FW_BOLD, 0, 0, 0, 0, 0, 0, 0, 0, "Arial");
    HGDIOBJ of = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(20, 20, 120));
    TextOutA(dc, 20, 12, "Hello from Win32 on ApexOS!", 27);
    SelectObject(dc, of);
    DeleteObject(f);
    SetTextColor(dc, RGB(0, 0, 0));
    RECT sr = { 20, 44, r.right - 20, 64 };
    DrawTextA(dc, Status, -1, &sr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_CREATE:
        SetTimer(h, 1, 30, NULL);
        return 0;
    case WM_TIMER: {
        if (Paused) return 0;
        RECT r;
        GetClientRect(h, &r);
        RECT old = { BallX - 16, BallY - 16, BallX + 16, BallY + 16 };
        BallX += Dx;
        BallY += Dy;
        if (BallX < 15 || BallX > r.right - 15) Dx = -Dx;
        if (BallY < 70 || BallY > r.bottom - 130) Dy = -Dy;
        RECT now = { BallX - 16, BallY - 16, BallX + 16, BallY + 16 };
        InvalidateRect(h, &old, FALSE);
        InvalidateRect(h, &now, FALSE);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        /* drawn off screen first, then copied: no flicker */
        RECT r;
        GetClientRect(h, &r);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, r.right, r.bottom);
        HGDIOBJ old = SelectObject(mem, bmp);
        Paint(h, mem);
        BitBlt(dc, 0, 0, r.right, r.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_LBUTTONDOWN:
        if (DotCount < 64) { Dots[DotCount].x = (short)LOWORD(l); Dots[DotCount].y = (short)HIWORD(l); DotCount++; }
        wsprintfA(Status, "Dot %d at %d, %d.", DotCount, (short)LOWORD(l), (short)HIWORD(l));
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_RBUTTONUP: {
        HMENU pop = CreatePopupMenu();
        AppendMenuA(pop, MF_STRING, IDM_NEW, "Clear the dots");
        AppendMenuA(pop, MF_STRING, IDM_FORM, "Open the form...");
        AppendMenuA(pop, MF_SEPARATOR, 0, NULL);
        AppendMenuA(pop, MF_STRING | (Paused ? MF_CHECKED : 0), IDM_PAUSE, "Paused");
        POINT p = { (short)LOWORD(l), (short)HIWORD(l) };
        ClientToScreen(h, &p);
        TrackPopupMenu(pop, TPM_LEFTALIGN, p.x, p.y, 0, h, NULL);
        DestroyMenu(pop);
        return 0;
    }
    case WM_KEYDOWN:
        switch (w) {
        case VK_LEFT: BallX -= 10; break;
        case VK_RIGHT: BallX += 10; break;
        case VK_UP: BallY -= 10; break;
        case VK_DOWN: BallY += 10; break;
        default: return 0;
        }
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_CHAR:
        wsprintfA(Status, "You typed '%c' (code %d).", (int)w >= 32 ? (int)w : '?', (int)w);
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case IDM_NEW: DotCount = 0; lstrcpyA(Status, "Cleared."); InvalidateRect(h, NULL, FALSE); break;
        case IDM_EXIT: DestroyWindow(h); break;
        case IDM_ABOUT: DialogBoxA(Inst, MAKEINTRESOURCEA(IDD_ABOUT), h, AboutProc); break;
        case IDM_FORM: DialogBoxA(Inst, MAKEINTRESOURCEA(IDD_FORM), h, FormProc); InvalidateRect(h, NULL, FALSE); break;
        case IDM_MSG: {
            int r = MessageBoxA(h, "Do you like this test program?", "A question", MB_YESNOCANCEL | MB_ICONQUESTION);
            wsprintfA(Status, "MessageBox returned %d.", r);
            InvalidateRect(h, NULL, FALSE);
            break;
        }
        case IDM_RED: case IDM_BLUE: {
            HMENU v = GetSubMenu(GetMenu(h), 1);
            CheckMenuItem(v, IDM_RED, LOWORD(w) == IDM_RED ? MF_CHECKED : MF_UNCHECKED);
            CheckMenuItem(v, IDM_BLUE, LOWORD(w) == IDM_BLUE ? MF_CHECKED : MF_UNCHECKED);
            BallColor = LOWORD(w) == IDM_RED ? RGB(220, 40, 40) : RGB(40, 80, 220);
            InvalidateRect(h, NULL, FALSE);
            break;
        }
        case IDM_PAUSE: Paused = !Paused; break;
        }
        return 0;
    case WM_CLOSE:
        if (MessageBoxA(h, "Close Hello?", "Hello", MB_OKCANCEL | MB_ICONQUESTION) == IDOK) DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        KillTimer(h, 1);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

int WINAPI WinMain(HINSTANCE hi, HINSTANCE prev, LPSTR cmd, int show)
{
    Inst = hi;
    WNDCLASSA wc = { 0 };
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hi;
    wc.hIcon = LoadIconA(hi, MAKEINTRESOURCEA(IDI_APP));
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszMenuName = MAKEINTRESOURCEA(IDM_MAIN);
    wc.lpszClassName = "HelloClass";
    if (!RegisterClassA(&wc)) return 1;
    HWND h = CreateWindowExA(0, "HelloClass", "Hello - Win32 on ApexOS", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 640, 480,
                             NULL, NULL, hi, NULL);
    if (!h) return 2;
    ShowWindow(h, show);
    UpdateWindow(h);
    HACCEL acc = LoadAcceleratorsA(hi, MAKEINTRESOURCEA(IDA_MAIN));
    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        if (!TranslateAcceleratorA(h, acc, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }
    return (int)msg.wParam;
}
