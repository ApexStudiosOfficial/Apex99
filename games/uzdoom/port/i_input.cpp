/*
** i_input.cpp - UZDoom on ApexOS: the keyboard and mouse.
**
** ApexOS game windows report keys as PC scan codes (set 1, | 0x100 for the E0
** keys), which are what DirectInput's DIK_ codes are: E0 keys become 0x80 | code.
** In the game the mouse is captured and moves come as relative steps; in menus and
** the console the system's pointer is used, and the GUI gets its coordinates.
**
** Copyright 1999-2016 Randy Heit
** Copyright 2017-2025 GZDoom Maintainers and Contributors
** Copyright 2025-2026 UZDoom Maintainers and Contributors
** ApexOS port 2026
**
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

#include "basics.h"
#include "c_buttons.h"
#include "c_cvars.h"
#include "d_eventbase.h"
#include "d_gui.h"
#include "dikeys.h"
#include "engineerrors.h"
#include "i_interface.h"
#include "keydef.h"
#include "m_haptics.h"
#include "m_joy.h"
#include "v_video.h"
#include "i_soundinternal.h"
#include "apexos_port.h"

bool GUICapture;
static bool NativeMouse = true;
static bool UserFreedMouse;     // Ctrl+Alt let the mouse go; a click in the window takes it back
static int MouseX, MouseY;

CVAR(Bool, use_mouse, true, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)

extern bool AppActive;

// the character on each key, unshifted, for the menus (a US keyboard)
static const char DIKChar[0x40] = {
	0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 8, 9,
	'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', 13, 0, 'a', 's',
	'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\', 'z', 'x', 'c', 'v',
	'b', 'n', 'm', ',', '.', '/', 0, '*', 0, ' ', 0, 0, 0, 0, 0, 0,
};

static int ToDIK(int key)
{
	return (key & 0x100) ? (0x80 | (key & 0x7f)) : (key & 0x7f);
}

static int Mods()
{
	return ((ApexPort::IsKeyDown(DIK_LSHIFT) || ApexPort::IsKeyDown(DIK_RSHIFT)) ? GKM_SHIFT : 0) |
		((ApexPort::IsKeyDown(DIK_LCONTROL) || ApexPort::IsKeyDown(DIK_RCONTROL)) ? GKM_CTRL : 0) |
		((ApexPort::IsKeyDown(DIK_LMENU) || ApexPort::IsKeyDown(DIK_RMENU)) ? GKM_ALT : 0);
}

static void I_CheckGUICapture()
{
	bool wantCapt = sysCallbacks.WantGuiCapture && sysCallbacks.WantGuiCapture();
	if (wantCapt != GUICapture)
	{
		GUICapture = wantCapt;
		if (wantCapt) buttonMap.ResetButtonStates();
	}
}

void I_SetMouseCapture() {}
void I_ReleaseMouseCapture() {}

static void I_CheckNativeMouse()
{
	int win = ApexPort::ExistingWindow();
	if (!win) return;
	bool focus = ApexPort::HasFocus();
	bool captureModeInGame = sysCallbacks.CaptureModeInGame && sysCallbacks.CaptureModeInGame();
	bool wantNative = !focus || !use_mouse || GUICapture || !captureModeInGame || UserFreedMouse;
	if (!wantNative && sysCallbacks.WantNativeMouse && sysCallbacks.WantNativeMouse())
		wantNative = true;
	if (wantNative != NativeMouse)
	{
		NativeMouse = wantNative;
		ApexWinCaptureMouse(win, !wantNative);
	}
}

static void PostGUI(int subtype, int data1 = 0, int data2 = 0)
{
	event_t event = {};
	event.type = EV_GUI_Event;
	event.subtype = subtype;
	event.data1 = data1;
	event.data2 = data2;
	event.data3 = Mods();
	D_PostEvent(&event);
}

static void GUIMouse(int subtype)
{
	event_t event = {};
	event.type = EV_GUI_Event;
	event.subtype = subtype;
	event.data1 = MouseX;
	event.data2 = MouseY;
	if (screen) screen->ScaleCoordsFromWindow(event.data1, event.data2);
	event.data3 = Mods();
	D_PostEvent(&event);
}

static void KeyEvent(const APEX_EVENT &e)
{
	bool down = e.Type == APEX_EV_KEYDOWN;
	int dik = ToDIK(e.Key);
	bool repeat = down && ApexPort::IsKeyDown(dik);
	ApexPort::SetKeyDown(dik, down);
	if (!dik) return;

	if (!GUICapture)
	{
		if (repeat) return;
		event_t event = {};
		event.type = down ? EV_KeyDown : EV_KeyUp;
		event.data1 = dik;
		if (dik < 0x40 && DIKChar[dik]) event.data2 = DIKChar[dik];
		event.data3 = Mods();
		D_PostEvent(&event);
		return;
	}

	int gk = 0;
	switch (dik)
	{
	case DIK_NUMPADENTER: case DIK_RETURN: gk = GK_RETURN; break;
	case DIK_PRIOR: gk = GK_PGUP; break;
	case DIK_NEXT: gk = GK_PGDN; break;
	case DIK_END: gk = GK_END; break;
	case DIK_HOME: gk = GK_HOME; break;
	case DIK_LEFT: gk = GK_LEFT; break;
	case DIK_RIGHT: gk = GK_RIGHT; break;
	case DIK_UP: gk = GK_UP; break;
	case DIK_DOWN: gk = GK_DOWN; break;
	case DIK_DELETE: gk = GK_DEL; break;
	case DIK_ESCAPE: gk = GK_ESCAPE; break;
	case DIK_BACK: gk = GK_BACKSPACE; break;
	case DIK_TAB: gk = GK_TAB; break;
	case DIK_F1: case DIK_F2: case DIK_F3: case DIK_F4: case DIK_F5:
	case DIK_F6: case DIK_F7: case DIK_F8: case DIK_F9: case DIK_F10:
		gk = GK_F1 + (dik - DIK_F1); break;
	case DIK_F11: gk = GK_F11; break;
	case DIK_F12: gk = GK_F12; break;
	default:
		if (dik < 0x40 && DIKChar[dik]) gk = DIKChar[dik];
		break;
	}
	if (gk && gk < 128)
	{
		PostGUI(down ? (repeat ? EV_GUI_KeyRepeat : EV_GUI_KeyDown) : EV_GUI_KeyUp, toupper(gk));
	}
	// the character typed, for text entry
	if (down && e.Ch >= 32 && e.Ch != 127)
	{
		PostGUI(EV_GUI_Char, (int16_t)e.Ch, !!(Mods() & GKM_ALT));
	}
}

static void ButtonEvent(const APEX_EVENT &e)
{
	bool down = e.Type == APEX_EV_BUTTONDOWN;
	MouseX = e.X;
	MouseY = e.Y;
	if (UserFreedMouse)
	{
		if (down && !GUICapture) UserFreedMouse = false;   // this click takes the mouse back
		if (!GUICapture) return;
	}
	if (!GUICapture)
	{
		event_t event = {};
		event.type = down ? EV_KeyDown : EV_KeyUp;
		event.data1 = e.Button == 1 ? KEY_MOUSE1 : e.Button == 2 ? KEY_MOUSE2 : KEY_MOUSE3;
		D_PostEvent(&event);
		return;
	}
	int sub;
	if (e.Button == 1) sub = down ? EV_GUI_LButtonDown : EV_GUI_LButtonUp;
	else if (e.Button == 2) sub = down ? EV_GUI_RButtonDown : EV_GUI_RButtonUp;
	else sub = down ? EV_GUI_MButtonDown : EV_GUI_MButtonUp;
	GUIMouse(sub);
}

static bool DebugInput = getenv("UZDOOM_DEBUG_INPUT") != nullptr;

static void HandleEvent(const APEX_EVENT &e)
{
	if (DebugInput) fprintf(stderr, "input: type %d key %x gui %d native %d\n", e.Type, e.Key, GUICapture, NativeMouse);
	switch (e.Type)
	{
	case APEX_EV_CLOSE:
		throw CExitEvent(0);

	case APEX_EV_FOCUS:
		S_SetSoundPaused(1);
		AppActive = true;
		break;

	case APEX_EV_BLUR:
		S_SetSoundPaused(0);
		AppActive = false;
		for (int i = 0; i < 256; i++)
		{
			if (ApexPort::IsKeyDown(i))
			{
				// keys held while the window lost focus are let go
				ApexPort::SetKeyDown(i, false);
				event_t event = {};
				event.type = EV_KeyUp;
				event.data1 = i;
				if (!GUICapture) D_PostEvent(&event);
			}
		}
		break;

	case APEX_EV_MOUSELOST:
		UserFreedMouse = true;
		NativeMouse = true;
		break;

	case APEX_EV_RESIZE:
		if (!vid_fullscreen && e.W > 0 && e.H > 0)
		{
			win_w = e.W;
			win_h = e.H;
		}
		break;

	case APEX_EV_KEYDOWN:
	case APEX_EV_KEYUP:
		KeyEvent(e);
		break;

	case APEX_EV_BUTTONDOWN:
	case APEX_EV_BUTTONUP:
		ButtonEvent(e);
		break;

	case APEX_EV_MOUSEMOVE:
		MouseX = e.X;
		MouseY = e.Y;
		if (GUICapture) GUIMouse(EV_GUI_MouseMove);
		else if (!NativeMouse && use_mouse && (e.DX || e.DY)) PostMouseMove(e.DX, e.DY);
		break;

	case APEX_EV_WHEEL:
		if (GUICapture) PostGUI(e.Wheel > 0 ? EV_GUI_WheelUp : EV_GUI_WheelDown);
		else
		{
			event_t event = {};
			event.type = EV_KeyDown;
			event.data1 = e.Wheel > 0 ? KEY_MWHEELUP : KEY_MWHEELDOWN;
			D_PostEvent(&event);
			event.type = EV_KeyUp;
			D_PostEvent(&event);
		}
		break;
	}
}

void I_GetEvent()
{
	int win = ApexPort::ExistingWindow();
	if (!win) return;
	APEX_EVENT e;
	while (ApexWinPollEvent(win, &e))
		HandleEvent(e);
}

void I_StartTic()
{
	I_CheckGUICapture();
	I_CheckNativeMouse();
	I_GetEvent();
	Joy_RumbleTick();
}

void I_ProcessJoysticks();
void I_StartFrame()
{
	I_ProcessJoysticks();
}
