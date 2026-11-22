/*
** apexos_port.h - UZDoom on ApexOS: what the platform files share.
**
** UZDoom runs as an ApexOS POSIX program. Its one game window is an ApexOS game
** window (apexpx.h): frames go to it as 32-bit pixels, and keys come back as PC
** scan codes, which are the DirectInput (DIK_) codes the engine uses anyway.
**
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once
#include "apexpx.h"

namespace ApexPort
{
	int  Window();                  // the game window, made the first time it's asked for
	int  ExistingWindow();          // ... or 0 if there isn't one
	void CloseWindow();
	void GetClientSize(int &w, int &h);
	bool IsKeyDown(int dik);        // DIK_ code
	void SetKeyDown(int dik, bool down);
	void ShowStatus(const char *text, int pos, int max);   // while starting up
	bool HasFocus();
}

void I_ApexPresent(const uint32_t *pixels, int width, int height, int pitch);
