/*
** i_system.cpp - UZDoom on ApexOS: errors, printing, the IWAD picker, the
** clipboard and timing.
**
** Copyright 1999-2016 Randy Heit
** Copyright 2017-2025 GZDoom Maintainers and Contributors
** Copyright 2025-2026 UZDoom Maintainers and Contributors
** ApexOS port 2026
**
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "c_cvars.h"
#include "i_interface.h"
#include "palutil.h"
#include "printf.h"
#include "st_start.h"
#include "v_font.h"
#include "vm.h"
#include "dikeys.h"
#include "widgets/errorwindow.h"
#include "widgets/launcherwindow.h"
#include "apexos_port.h"

double PerfToSec, PerfToMillisec;
bool PerfAvailable;
CVAR(String, queryiwad_key, "shift", CVAR_GLOBALCONFIG | CVAR_ARCHIVE);
EXTERN_CVAR(Bool, longsavemessages)

static TArray<FString> g_AllPrintOutput;

void I_SetIWADInfo() {}

extern "C" int I_FileAvailable(const char* filename) { return 0; }

void I_ShowFatalError(const char *message)
{
	if (CVMAbortException::stacktrace.IsNotEmpty())
		Printf("%s", CVMAbortException::stacktrace.GetChars());
	fprintf(stderr, "\n%s\n", message);

	// the game window goes; the error and the console log show in their own window
	ApexPort::CloseWindow();
	if (!batchrun)
	{
		std::string alltext;
		for (const FString& line : g_AllPrintOutput)
			alltext.append(line.GetChars(), line.Len());
		ErrorWindow::ExecModal(message, alltext);
	}
}

// the processor's time stamp counter, measured against the system clock
void CalculateCPUSpeed()
{
	struct timespec a, b;
	clock_gettime(CLOCK_MONOTONIC, &a);
	uint64_t t0 = __builtin_ia32_rdtsc();
	do clock_gettime(CLOCK_MONOTONIC, &b);
	while ((b.tv_sec - a.tv_sec) * 1000000000LL + (b.tv_nsec - a.tv_nsec) < 50000000LL);
	uint64_t t1 = __builtin_ia32_rdtsc();
	double ns = (b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec);
	double hz = (t1 - t0) * 1e9 / ns;
	if (hz < 1e6) return;
	PerfAvailable = true;
	PerfToSec = 1. / hz;
	PerfToMillisec = PerfToSec * 1000.;
	if (!batchrun) Printf("CPU speed: %.0f MHz\n", hz / 1e6);
}

// the console's text, without its colour codes, to the system's log
void I_PrintStr(const char *cp)
{
	g_AllPrintOutput.Push(cp);
	FString out;
	for (const char *s = cp; *s; )
	{
		if (*s == 0x1c)
		{
			s++;
			if (*s == '[') { while (*s && *s != ']') s++; if (*s) s++; }
			else if (*s) s++;
		}
		else if (*s >= 0x1d && *s <= 0x1f) s++;
		else out += *s++;
	}
	fputs(out.GetChars(), stdout);
	fflush(stdout);
}

bool HoldingQueryKey(const char* key)
{
	if (!stricmp(key, "shift"))
		return ApexPort::IsKeyDown(DIK_LSHIFT) || ApexPort::IsKeyDown(DIK_RSHIFT);
	if (!stricmp(key, "control") || !stricmp(key, "ctrl"))
		return ApexPort::IsKeyDown(DIK_LCONTROL) || ApexPort::IsKeyDown(DIK_RCONTROL);
	return false;
}

bool I_PickIWad (bool showwin, FStartupSelectionInfo& info)
{
	if (!showwin) return true;
	return LauncherWindow::ExecModal(info);
}

void I_PutInClipboard (const char *str)
{
	ApexClipboardSetText(str, -1);
}

FString I_GetFromClipboard (bool use_primary_selection)
{
	char buf[4096];
	int n = ApexClipboardGetText(buf, sizeof(buf));
	if (n <= 0) return "";
	if (n >= (int)sizeof(buf)) n = sizeof(buf) - 1;
	buf[n] = 0;
	return buf;
}

FString I_GetCWD()
{
	char* curdir = getcwd(NULL, 0);
	if (!curdir) return "";
	FString ret(curdir);
	free(curdir);
	return ret;
}

bool I_ChDir(const char* path)
{
	return chdir(path) == 0;
}

unsigned int I_MakeRNGSeed()
{
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	return (unsigned)(ts.tv_sec * 1000003u) ^ (unsigned)ts.tv_nsec ^ (unsigned)__builtin_ia32_rdtsc();
}

void I_OpenShellFolder(const char* infolder)
{
	// ApexOS paths look like /c/Users/...; the shell wants C:\Users\...
	FString path = infolder;
	if (path.Len() >= 2 && path[0] == '/' && path[2 - 1] != 0 && (path.Len() == 2 || path[2] == '/'))
	{
		FString win;
		win.Format("%c:%s", toupper(path[1]), path.GetChars() + 2);
		win.ReplaceChars('/', '\\');
		path = win;
	}
	if (longsavemessages) Printf("Opening folder: %s\n", path.GetChars());
	ApexOpenUrl(path.GetChars());
}
