/*
** zwidget_apexos.cpp - ZWidget's display backend for ApexOS: the windows UZDoom
** uses before and outside the game (the game picker, the error window) are ApexOS
** game windows that ZWidget paints into itself.
**
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <string.h>
#include <time.h>
#include <unistd.h>
#include <vector>
#include <list>
#include <memory>
#include <functional>
#include <algorithm>

#include "zwidget/window/window.h"
#include "apexos_port.h"

static uint64_t NowMs()
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

// PC scan code (| 0x100 for E0) -> ZWidget's key (Windows virtual-key numbers)
static InputKey ScanToInputKey(int key)
{
	static const uint8_t vk[0x60] = {
		0, 0x1B, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', 0xBD, 0xBB, 0x08, 0x09,
		'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', 0xDB, 0xDD, 0x0D, 0xA2, 'A', 'S',
		'D', 'F', 'G', 'H', 'J', 'K', 'L', 0xBA, 0xDE, 0xC0, 0xA0, 0xDC, 'Z', 'X', 'C', 'V',
		'B', 'N', 'M', 0xBC, 0xBE, 0xBF, 0xA1, 0x6A, 0x12, 0x20, 0x14, 0x70, 0x71, 0x72, 0x73, 0x74,
		0x75, 0x76, 0x77, 0x78, 0x79, 0x90, 0x91, 0x67, 0x68, 0x69, 0x6D, 0x64, 0x65, 0x66, 0x6B, 0x61,
		0x62, 0x63, 0x60, 0x6E, 0, 0, 0, 0x7A, 0x7B, 0, 0, 0, 0, 0, 0, 0,
	};
	if (key & 0x100)
	{
		switch (key & 0xff)
		{
		case 0x1C: return InputKey::Enter;
		case 0x1D: return InputKey::RControl;
		case 0x35: return InputKey::GreySlash;
		case 0x38: return InputKey::Alt;
		case 0x47: return InputKey::Home;
		case 0x48: return InputKey::Up;
		case 0x49: return InputKey::PageUp;
		case 0x4B: return InputKey::Left;
		case 0x4D: return InputKey::Right;
		case 0x4F: return InputKey::End;
		case 0x50: return InputKey::Down;
		case 0x51: return InputKey::PageDown;
		case 0x52: return InputKey::Insert;
		case 0x53: return InputKey::Delete;
		default: return InputKey::None;
		}
	}
	key &= 0xff;
	return key < 0x60 ? (InputKey)vk[key] : InputKey::None;
}

static void EncodeUtf8(std::string &s, int c)
{
	if (c < 0x80) s += (char)c;
	else if (c < 0x800) { s += (char)(0xC0 | (c >> 6)); s += (char)(0x80 | (c & 0x3F)); }
	else { s += (char)(0xE0 | (c >> 12)); s += (char)(0x80 | ((c >> 6) & 0x3F)); s += (char)(0x80 | (c & 0x3F)); }
}

class ApexDisplayWindow;
static std::list<ApexDisplayWindow *> Windows;

class ApexDisplayWindow : public DisplayWindow
{
public:
	DisplayWindowHost *Host;
	int Handle = 0;
	std::string Title = "UZDoom";
	int W, H;
	bool NeedPaint = true, Notified = false, NeedGeometry = true;
	bool Keys[512] = {};
	uint64_t LastClick = 0;
	int LastClickX = -100, LastClickY = -100;

	ApexDisplayWindow(DisplayWindowHost *host, WindowParams params) : Host(host)
	{
		W = params.size.width ? params.size.width : 640;
		H = params.size.height ? params.size.height : 480;
		Windows.push_back(this);
	}
	~ApexDisplayWindow()
	{
		Windows.remove(this);
		if (Handle) ApexWinDestroy(Handle);
	}

	void Make()
	{
		if (Handle) return;
		Handle = ApexWinCreate(Title.c_str(), W, H, 0);
		char path[PATH_MAX];
		ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 16);
		while (n > 0 && path[n - 1] != '/') n--;
		if (n > 0 && Handle)
		{
			memcpy(path + n, "UZDOOM16.AIM", 13);
			ApexWinSetIcon(Handle, path);
		}
		NeedGeometry = NeedPaint = true;
	}

	void SetWindowTitle(const std::string &text) override { Title = text; if (Handle) ApexWinSetTitle(Handle, text.c_str()); }
	void SetWindowIcon(const std::vector<std::shared_ptr<Image>> &images) override {}
	void SetWindowFrame(const Rect &box) override { SetClientFrame(box); }
	void SetClientFrame(const Rect &box) override
	{
		W = std::max(1, (int)box.width);
		H = std::max(1, (int)box.height);
		if (Handle) ApexWinSetSize(Handle, W, H);
		NeedGeometry = NeedPaint = true;
	}
	void Show() override { Make(); }
	void Restore() override { Make(); }
	void ShowFullscreen() override { Make(); ApexWinSetFullscreen(Handle, 1); }
	void ShowMaximized() override { Make(); }
	void ShowMinimized() override { Make(); }
	void ShowNormal() override { Make(); if (ApexWinIsFullscreen(Handle)) ApexWinSetFullscreen(Handle, 0); }
	bool IsWindowFullscreen() override { return Handle && ApexWinIsFullscreen(Handle); }
	void Hide() override { if (Handle) { ApexWinDestroy(Handle); Handle = 0; } }
	void Activate() override {}
	void ShowCursor(bool enable) override {}
	void LockCursor() override { if (Handle) ApexWinCaptureMouse(Handle, 1); }
	void UnlockCursor() override { if (Handle) ApexWinCaptureMouse(Handle, 0); }
	void CaptureMouse() override {}
	void ReleaseMouseCapture() override {}
	void Update() override { NeedPaint = true; }
	bool GetKeyState(InputKey key) override
	{
		if (key == InputKey::Shift) return Keys[0x2A] || Keys[0x36];
		if (key == InputKey::Ctrl) return Keys[0x1D] || Keys[0x11D];
		if (key == InputKey::Alt) return Keys[0x38] || Keys[0x138];
		for (int i = 0; i < 512; i++)
			if (Keys[i] && ScanToInputKey(i) == key) return true;
		return false;
	}
	void SetCursor(StandardCursor cursor) override {}

	Rect GetWindowFrame() const override { return Rect(0, 0, W, H); }
	Size GetClientSize() const override
	{
		int w = W, h = H;
		if (Handle) ApexWinGetSize(Handle, &w, &h);
		return Size(w, h);
	}
	int GetPixelWidth() const override { return (int)GetClientSize().width; }
	int GetPixelHeight() const override { return (int)GetClientSize().height; }
	double GetDpiScale() const override { return 1.0; }

	Point MapFromGlobal(const Point &pos) const override { return pos; }
	Point MapToGlobal(const Point &pos) const override { return pos; }

	void SetBorderColor(uint32_t bgra8) override {}
	void SetCaptionColor(uint32_t bgra8) override {}
	void SetCaptionTextColor(uint32_t bgra8) override {}

	void PresentBitmap(int width, int height, const uint32_t *pixels) override
	{
		if (Handle) ApexWinPresent(Handle, pixels, width, height, width);
	}

	std::string GetClipboardText() override
	{
		std::vector<char> buf(65536);
		int n = ApexClipboardGetText(buf.data(), (int)buf.size());
		if (n <= 0) return "";
		return std::string(buf.data(), std::min(n, (int)buf.size()));
	}
	void SetClipboardText(const std::string &text) override { ApexClipboardSetText(text.c_str(), (int)text.size()); }

	void *GetNativeHandle() override { return &Handle; }
	std::vector<std::string> GetVulkanInstanceExtensions() override { return {}; }
	VkSurfaceKHR CreateVulkanSurface(VkInstance instance) override { return {}; }
	void NotifyWindow() override { Notified = true; }

	// one event; the handler may delete this window, so nothing touches it after
	bool PumpOne()
	{
		APEX_EVENT e;
		if (!Handle || !ApexWinPollEvent(Handle, &e)) return false;
		{
			switch (e.Type)
			{
			case APEX_EV_CLOSE: Host->OnWindowClose(); break;
			case APEX_EV_FOCUS: Host->OnWindowActivated(); break;
			case APEX_EV_BLUR: Host->OnWindowDeactivated(); break;
			case APEX_EV_RESIZE: NeedGeometry = NeedPaint = true; break;
			case APEX_EV_MOUSEMOVE:
				Host->OnWindowMouseMove(Point(e.X, e.Y));
				if (e.DX || e.DY) Host->OnWindowRawMouseMove(e.DX, e.DY);
				break;
			case APEX_EV_BUTTONDOWN:
			case APEX_EV_BUTTONUP:
			{
				InputKey k = e.Button == 1 ? InputKey::LeftMouse : e.Button == 2 ? InputKey::RightMouse : InputKey::MiddleMouse;
				if (e.Type == APEX_EV_BUTTONDOWN)
				{
					uint64_t now = NowMs();
					bool dbl = now - LastClick < 450 && abs(e.X - LastClickX) < 5 && abs(e.Y - LastClickY) < 5;
					LastClick = dbl ? 0 : now;
					LastClickX = e.X; LastClickY = e.Y;
					if (dbl) Host->OnWindowMouseDoubleclick(Point(e.X, e.Y), k);
					else Host->OnWindowMouseDown(Point(e.X, e.Y), k);
				}
				else Host->OnWindowMouseUp(Point(e.X, e.Y), k);
				break;
			}
			case APEX_EV_WHEEL:
				Host->OnWindowMouseWheel(Point(e.X, e.Y), e.Wheel > 0 ? InputKey::MouseWheelUp : InputKey::MouseWheelDown);
				break;
			case APEX_EV_KEYDOWN:
			case APEX_EV_KEYUP:
			{
				bool down = e.Type == APEX_EV_KEYDOWN;
				Keys[e.Key & 511] = down;
				InputKey k = ScanToInputKey(e.Key);
				if (k != InputKey::None)
				{
					if (down) Host->OnWindowKeyDown(k);
					else Host->OnWindowKeyUp(k);
				}
				if (down && e.Ch >= 32 && e.Ch != 127)
				{
					std::string s;
					EncodeUtf8(s, e.Ch);
					Host->OnWindowKeyChar(s);
				}
				break;
			}
			}
		}
		return true;
	}

	void Idle()
	{
		// the widgets learn the window's size from this, as from a resize
		if (NeedGeometry) { NeedGeometry = false; Host->OnWindowGeometryChanged(); return; }
		if (Notified) { Notified = false; Host->OnWindowNotified(); return; }
		if (Handle && NeedPaint) { NeedPaint = false; Host->OnWindowPaint(); }
	}
};

struct ApexTimer { int id; uint64_t due; int interval; std::function<void()> fn; };

class ApexDisplayBackend : public DisplayBackend
{
	std::vector<ApexTimer> Timers;
	int NextTimer = 1;
	bool Exit = false;

public:
	std::unique_ptr<DisplayWindow> Create(DisplayWindowHost *windowHost, DisplayWindow *owner, RenderAPI renderAPI, WindowParams params) override
	{
		return std::make_unique<ApexDisplayWindow>(windowHost, params);
	}

	void ProcessEvents() override
	{
		// a copy: handlers may open or close windows
		std::vector<ApexDisplayWindow *> list(Windows.begin(), Windows.end());
		auto alive = [](ApexDisplayWindow *w) { return std::find(Windows.begin(), Windows.end(), w) != Windows.end(); };
		for (auto w : list)
		{
			for (int n = 0; n < 256 && alive(w) && w->PumpOne(); n++) {}
			if (alive(w)) w->Idle();
		}
		uint64_t now = NowMs();
		for (size_t i = 0; i < Timers.size(); i++)
		{
			if (Timers[i].due <= now)
			{
				Timers[i].due = now + std::max(Timers[i].interval, 1);
				int id = Timers[i].id;
				auto fn = Timers[i].fn;
				fn();
				// the timer may have stopped itself
				if (i >= Timers.size() || Timers[i].id != id) break;
			}
		}
	}

	void RunLoop() override
	{
		Exit = false;
		while (!Exit)
		{
			ProcessEvents();
			if (!Exit) usleep(10000);
		}
	}

	void ExitLoop() override { Exit = true; }

	void *StartTimer(int timeoutMilliseconds, std::function<void()> onTimer) override
	{
		int id = NextTimer++;
		Timers.push_back({ id, NowMs() + timeoutMilliseconds, timeoutMilliseconds, std::move(onTimer) });
		return (void *)(intptr_t)id;
	}

	void StopTimer(void *timerID) override
	{
		int id = (int)(intptr_t)timerID;
		Timers.erase(std::remove_if(Timers.begin(), Timers.end(), [id](const ApexTimer &t) { return t.id == id; }), Timers.end());
	}

	Size GetScreenSize() override
	{
		int w = 1024, h = 768;
		ApexScreenGetSize(&w, &h);
		return Size(w, h);
	}
};

std::unique_ptr<DisplayBackend> ApexCreateDisplayBackend()
{
	return std::make_unique<ApexDisplayBackend>();
}
