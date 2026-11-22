/*
** i_main.cpp - UZDoom on ApexOS: where it starts.
**
** Copyright 1998-2007 Randy Heit
** Copyright 2017-2025 GZDoom Maintainers and Contributors
** Copyright 2025-2026 UZDoom Maintainers and Contributors
** ApexOS port 2026
**
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <locale.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <strings.h>
#include <vector>

#include "c_console.h"
#include "cmdlib.h"
#include "engineerrors.h"
#include "i_interface.h"
#include "i_system.h"
#include "m_argv.h"
#include "printf.h"
#include "version.h"
#include "zstring.h"
#include "zwidget/window/window.h"
#include "apexos_port.h"

int GameMain();
void I_StartupJoysticks();
std::unique_ptr<DisplayBackend> ApexCreateDisplayBackend();

extern const char * const BACKEND = "ApexOS";
FString sys_ostype;
FArgs *Args;

FString I_DetectOS()
{
	sys_ostype = "ApexOS i386";
	return "ApexOS (Milestone 14 or newer)";
}

// a game file opened from the shell (UZDoom.exe C:\...\DOOM2.WAD) is played as the
// game when it is one (an IWAD), and added as a mod otherwise
static bool IsIWAD(const char *path)
{
	size_t n = strlen(path);
	if (n < 5 || (strcasecmp(path + n - 4, ".wad") && strcasecmp(path + n - 5, ".iwad"))) return false;
	FILE *f = fopen(path, "rb");
	if (!f) return false;
	char magic[4] = {};
	bool iwad = fread(magic, 1, 4, f) == 4 && !memcmp(magic, "IWAD", 4);
	fclose(f);
	return iwad;
}

int main (int argc, char **argv)
{
	setenv("LC_NUMERIC", "C", 1);
	setlocale(LC_ALL, "C");

	std::vector<char *> args(argv, argv + argc);
	for (size_t i = 1; i < args.size(); i++)
	{
		if (args[i][0] == '-' || args[i][0] == '+') break;
		if (IsIWAD(args[i]))
		{
			// -iwad goes last, so the files before it stay loose files (mods)
			char *iwad = args[i];
			args.erase(args.begin() + i);
			args.push_back((char *)"-iwad");
			args.push_back(iwad);
			break;
		}
	}
	Args = new FArgs((int)args.size(), args.data());

	// the program's folder, from the system
	char program[PATH_MAX];
	ssize_t n = readlink("/proc/self/exe", program, sizeof(program) - 1);
	if (n <= 0)
	{
		strcpy(program, argv[0]);
		n = strlen(program);
	}
	program[n] = 0;
	char *slash = strrchr(program, '/');
	if (slash) slash[1] = 0;
	else strcpy(program, "./");
	progdir = program;

	DisplayBackend::Set(ApexCreateDisplayBackend());
	I_StartupJoysticks();

	const int result = GameMain();

	ApexPort::CloseWindow();
	return result;
}
