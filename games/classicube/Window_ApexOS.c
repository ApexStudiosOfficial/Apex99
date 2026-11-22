/*
 * Window_ApexOS.c - ClassiCube's window backend for ApexOS: a game window from
 * apexos.dll (ApexWinCreate), drawn with Apex GL in 3D and with a plain frame
 * buffer for the launcher; keys arrive as PC scan codes.
 */
#include "Core.h"
#if CC_WIN_BACKEND == CC_WIN_BACKEND_APEXOS
#include "_WindowBase.h"
#include "Graphics.h"
#include "String_.h"
#include "Funcs.h"
#include "Bitmap.h"
#include "Errors.h"
#include "ExtMath.h"
#include <stdint.h>
#include "apexpx.h"
#include <unistd.h>
#include <time.h>

static int win;

void Window_PreInit(void) { DisplayInfo.CursorVisible = true; }

void Window_Init(void) {
	int w = 1024, h = 768;
	ApexScreenGetSize(&w, &h);
	Input.Sources = INPUT_SOURCE_NORMAL;
	DisplayInfo.Width  = w;
	DisplayInfo.Height = h;
	DisplayInfo.Depth  = 32;
	DisplayInfo.ScaleX = 1;
	DisplayInfo.ScaleY = 1;
}

void Window_Free(void) { }

static void DoCreateWindow(int width, int height) {
	win = ApexWinCreate("ClassiCube", width, height, 0);
	if (!win) Process_Abort("Creating the window failed");
	ApexWinGetSize(win, &Window_Main.Width, &Window_Main.Height);
	Window_Main.Exists     = true;
	Window_Main.Focused    = true;
	Window_Main.Handle.val = win;
	Window_Main.UIScaleX   = DEFAULT_UI_SCALE_X;
	Window_Main.UIScaleY   = DEFAULT_UI_SCALE_Y;
	Window_Main.SoftKeyboardInstant = true;
	{
		/* the icon Setup put next to the program */
		char path[NATIVE_STR_LEN];
		int n = (int)readlink("/proc/self/exe", path, NATIVE_STR_LEN - 16);
		while (n > 0 && path[n - 1] != '/') n--;
		if (n > 0) { Mem_Copy(path + n, "CCUBE16.AIM", 12); ApexWinSetIcon(win, path); }
	}
}

void Window_Create2D(int width, int height) { DoCreateWindow(width, height); }
void Window_Create3D(int width, int height) { DoCreateWindow(width, height); }

void Window_Destroy(void) {
	if (win) ApexWinDestroy(win);
	win = 0;
}

void Window_SetTitle(const cc_string* title) {
	char str[NATIVE_STR_LEN];
	String_EncodeUtf8(str, title);
	ApexWinSetTitle(win, str);
}

void Clipboard_GetText(cc_string* value) {
	char buf[1024];
	int n = ApexClipboardGetText(buf, sizeof(buf));
	if (n > 0) String_AppendUtf8(value, buf, n);
}

void Clipboard_SetText(const cc_string* value) {
	char str[NATIVE_STR_LEN];
	int len = String_EncodeUtf8(str, value);
	ApexClipboardSetText(str, len);
}

int Window_GetWindowState(void) {
	return ApexWinIsFullscreen(win) ? WINDOW_STATE_FULLSCREEN : WINDOW_STATE_NORMAL;
}

cc_result Window_EnterFullscreen(void) { ApexWinSetFullscreen(win, 1); return 0; }
cc_result Window_ExitFullscreen(void)  { ApexWinSetFullscreen(win, 0); return 0; }
int Window_IsObscured(void) { return 0; }
void Window_Show(void) { }
void Window_SetSize(int width, int height) { ApexWinSetSize(win, width, height); }

void Window_RequestClose(void) {
	Window_Main.Exists = false;
	Event_RaiseVoid(&WindowEvents.Closing);
}

/* PC scan codes (set 1); E0 keys have 0x100 added */
static int MapScanCode(int k) {
	static const cc_uint8 plain[0x59] = {
		0, CCKEY_ESCAPE, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', CCKEY_MINUS, CCKEY_EQUALS, CCKEY_BACKSPACE, CCKEY_TAB,
		'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', CCKEY_LBRACKET, CCKEY_RBRACKET, CCKEY_ENTER, CCKEY_LCTRL, 'A', 'S',
		'D', 'F', 'G', 'H', 'J', 'K', 'L', CCKEY_SEMICOLON, CCKEY_QUOTE, CCKEY_TILDE, CCKEY_LSHIFT, CCKEY_BACKSLASH, 'Z', 'X', 'C', 'V',
		'B', 'N', 'M', CCKEY_COMMA, CCKEY_PERIOD, CCKEY_SLASH, CCKEY_RSHIFT, CCKEY_KP_MULTIPLY, CCKEY_LALT, CCKEY_SPACE, CCKEY_CAPSLOCK,
		CCKEY_F1, CCKEY_F2, CCKEY_F3, CCKEY_F4, CCKEY_F5,
		CCKEY_F6, CCKEY_F7, CCKEY_F8, CCKEY_F9, CCKEY_F10, CCKEY_NUMLOCK, CCKEY_SCROLLLOCK, CCKEY_KP7, CCKEY_KP8, CCKEY_KP9, CCKEY_KP_MINUS,
		CCKEY_KP4, CCKEY_KP5, CCKEY_KP6, CCKEY_KP_PLUS, CCKEY_KP1,
		CCKEY_KP2, CCKEY_KP3, CCKEY_KP0, CCKEY_KP_DECIMAL, 0, 0, 0, CCKEY_F11, CCKEY_F12,
	};
	if (k < 0x59) return plain[k];
	switch (k) {
	case 0x11C: return CCKEY_KP_ENTER;
	case 0x11D: return CCKEY_RCTRL;
	case 0x135: return CCKEY_KP_DIVIDE;
	case 0x137: return CCKEY_PRINTSCREEN;
	case 0x138: return CCKEY_RALT;
	case 0x147: return CCKEY_HOME;
	case 0x148: return CCKEY_UP;
	case 0x149: return CCKEY_PAGEUP;
	case 0x14B: return CCKEY_LEFT;
	case 0x14D: return CCKEY_RIGHT;
	case 0x14F: return CCKEY_END;
	case 0x150: return CCKEY_DOWN;
	case 0x151: return CCKEY_PAGEDOWN;
	case 0x152: return CCKEY_INSERT;
	case 0x153: return CCKEY_DELETE;
	case 0x15B: return CCKEY_LWIN;
	case 0x15C: return CCKEY_RWIN;
	}
	return INPUT_NONE;
}

static int lastX, lastY;

void Window_ProcessEvents(float delta) {
	APEX_EVENT e;
	int key;
	while (win && ApexWinPollEvent(win, &e)) {
		switch (e.Type) {
		case APEX_EV_KEYDOWN:
			key = MapScanCode(e.Key);
			if (key) Input_SetPressed(key);
			/* ApexOS doesn't send Ctrl/Alt combinations as text */
			if (e.Ch >= 32 && e.Ch < 127 && !(e.Mods & (APEX_MOD_CTRL | APEX_MOD_ALT)))
				Event_RaiseInt(&InputEvents.Press, e.Ch);
			break;
		case APEX_EV_KEYUP:
			key = MapScanCode(e.Key);
			if (key) Input_SetReleased(key);
			break;
		case APEX_EV_MOUSEMOVE:
			if (Input.RawMode) {
				Event_RaiseRawMove(&PointerEvents.RawMoved, (float)e.DX, (float)e.DY);
			} else {
				lastX = e.X; lastY = e.Y;
				Pointer_SetPosition(0, e.X, e.Y);
			}
			break;
		case APEX_EV_BUTTONDOWN:
		case APEX_EV_BUTTONUP:
			key = e.Button == 1 ? CCMOUSE_L : e.Button == 2 ? CCMOUSE_R : CCMOUSE_M;
			if (!Input.RawMode) Pointer_SetPosition(0, e.X, e.Y);
			Input_Set(key, e.Type == APEX_EV_BUTTONDOWN);
			break;
		case APEX_EV_WHEEL:
			Mouse_ScrollVWheel(e.Wheel / 120.0f);
			break;
		case APEX_EV_RESIZE:
			Window_Main.Width  = e.W;
			Window_Main.Height = e.H;
			Event_RaiseVoid(&WindowEvents.Resized);
			break;
		case APEX_EV_FOCUS:
		case APEX_EV_BLUR:
			Window_Main.Focused = e.Type == APEX_EV_FOCUS;
			Event_RaiseVoid(&WindowEvents.FocusChanged);
			break;
		case APEX_EV_MOUSELOST:
			/* Ctrl+Alt let the mouse go: act as if the window lost the focus (the game pauses) */
			Window_Main.Focused = false;
			Event_RaiseVoid(&WindowEvents.FocusChanged);
			Window_Main.Focused = true;
			break;
		case APEX_EV_CLOSE:
			Window_RequestClose();
			break;
		}
	}
}

static void Cursor_GetRawPos(int* x, int* y) { *x = lastX; *y = lastY; }
void Cursor_SetPosition(int x, int y) { lastX = x; lastY = y; }
static void Cursor_DoSetVisible(cc_bool visible) { }

static void ShowDialogCore(const char* title, const char* msg) {
	ApexMessageBox(win, title, msg);
}

cc_result Window_OpenFileDialog(const struct OpenFileDialogArgs* args) { return ERR_NOT_SUPPORTED; }
cc_result Window_SaveFileDialog(const struct SaveFileDialogArgs* args) { return ERR_NOT_SUPPORTED; }

void Window_AllocFramebuffer(struct Bitmap* bmp, int width, int height) {
	bmp->scan0  = (BitmapCol*)Mem_Alloc(width * height, 4, "window pixels");
	bmp->width  = width;
	bmp->height = height;
}

void Window_DrawFramebuffer(Rect2D r, struct Bitmap* bmp) {
	ApexWinPresent(win, (const uint32_t*)bmp->scan0, bmp->width, bmp->height, bmp->width);
}

void Window_FreeFramebuffer(struct Bitmap* bmp) { Mem_Free(bmp->scan0); }

void OnscreenKeyboard_Open(struct OpenKeyboardArgs* args) { }
void OnscreenKeyboard_SetText(const cc_string* text) { }
void OnscreenKeyboard_Close(void) { }

void Window_EnableRawMouse(void) {
	Input.RawMode = true;
	ApexWinCaptureMouse(win, 1);
}
void Window_UpdateRawMouse(void) { }
void Window_DisableRawMouse(void) {
	Input.RawMode = false;
	ApexWinCaptureMouse(win, 0);
}

void Gamepads_PreInit(void) { }
void Gamepads_Init(void) { }
void Gamepads_Process(float delta) { }


/*########################################################################################################################*
*-------------------------------------------------------Apex GL context--------------------------------------------------*
*#########################################################################################################################*/
#if CC_GFX_BACKEND_IS_GL()
static void* glctx;

void GLContext_Create(void) {
	glctx = ApexGlCreateContext(win);
	if (!glctx) Process_Abort("Creating the OpenGL context failed");
	ApexGlMakeCurrent(glctx);
}

void GLContext_Update(void) { }
cc_bool GLContext_TryRestore(void) { return true; }

void GLContext_Free(void) {
	ApexGlMakeCurrent(NULL);
	ApexGlDeleteContext(glctx);
	glctx = NULL;
}

void* GLContext_GetAddress(const char* function) { return ApexGlGetProcAddress(function); }

/* VSync: there is no vertical blank to wait for, so frames are paced to 60 a second on
   the system clock - each one shown at an even interval, and the time between them given
   back to the rest of ApexOS (and the game's sound) instead of drawing frames nobody sees */
static cc_bool vsyncOn;
static cc_uint64 nextFrameUs;

static cc_uint64 NowUs(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (cc_uint64)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static void WaitForFrame(void) {
	const cc_uint64 period = 16667;
	cc_uint64 now = NowUs();
	if (!nextFrameUs || now > nextFrameUs + period * 2) nextFrameUs = now;   /* fell behind: start again from here */
	nextFrameUs += period;
	for (;;) {
		now = NowUs();
		if (now >= nextFrameUs) break;
		cc_uint64 left = nextFrameUs - now;
		if (left > 2500) usleep((useconds_t)(left - 2000));                   /* sleep most of it ... */
		else if (left > 300) usleep(200);                                      /* ... and the rest in small steps */
		else break;
	}
}

cc_bool GLContext_SwapBuffers(void) {
	if (vsyncOn) WaitForFrame();
	ApexGlSwapBuffers(glctx);
	return true;
}

void GLContext_SetVSync(cc_bool vsync) { vsyncOn = vsync; nextFrameUs = 0; }
void GLContext_GetApiInfo(cc_string* info) {
	String_AppendConst(info, "Apex GL, drawn by the CPU\n");
}
#endif
#endif
