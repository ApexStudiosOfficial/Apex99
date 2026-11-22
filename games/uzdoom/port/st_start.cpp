/*
** st_start.cpp - UZDoom on ApexOS: the startup screen, a progress bar in the
** game window while the game data loads.
**
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#include "basics.h"
#include "st_start.h"
#include "apexos_port.h"

class FApexStartupScreen : public FStartupScreen
{
public:
	FApexStartupScreen(int max_progress) : FStartupScreen(max_progress)
	{
		ApexPort::ShowStatus(nullptr, 0, MaxPos);
	}
	void Progress(int advance) override
	{
		CurPos = min(CurPos + advance, MaxPos);
		ApexPort::ShowStatus(nullptr, CurPos, MaxPos);
	}
};

FStartupScreen *FStartupScreen::CreateInstance(int max_progress)
{
	return new FApexStartupScreen(max_progress);
}
