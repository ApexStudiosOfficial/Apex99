/*
** i_specialpaths.cpp - UZDoom on ApexOS: where its files go.
**
** Everything UZDoom writes (uzdoom.ini, saved games, screenshots, the cache) is
** kept in the user's folder, C:\Users\<name>\UZDoom. Game files (IWADs and mods)
** are looked for there, in its "wads" folder and next to UZDoom.exe.
**
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "cmdlib.h"
#include "engineerrors.h"
#include "printf.h"
#include "version.h"
#include "zstring.h"

extern bool netgame;

static const char *UserBase()
{
	static FString base;
	if (base.IsEmpty())
	{
		const char *home = getenv("HOME");
		base = FStringf("%s/UZDoom", home && *home ? home : "/c/ApexOS/Temp");
		mkdir(base.GetChars(), 0755);
	}
	return base.GetChars();
}

const char *GetConfigPath() { return UserBase(); }
const char *GetDataPath() { return UserBase(); }
const char *GetCachePath() { static FString p = FStringf("%s/cache", UserBase()); return p.GetChars(); }
const char *GetPicturesPath() { return UserBase(); }

FString GetUserFile (const char *file)
{
	FString path = FStringf("%s/", UserBase());
	struct stat info;
	if (stat(path.GetChars(), &info) == -1 && mkdir(path.GetChars(), 0755) == -1)
	{
		I_FatalError("Failed to create %s:\n%s", path.GetChars(), strerror(errno));
	}
	path += file;
	return path;
}

FString M_GetAppDataPath(bool create)
{
	FString path = UserBase();
	if (create) CreatePath(path.GetChars());
	return path;
}

FString M_GetCachePath(bool create, FString ns)
{
	FString path = FStringf("%s/%s", GetCachePath(), ns.GetChars());
	if (create) CreatePath(path.GetChars());
	return path;
}

FString M_GetAutoexecPath() { return GetUserFile("autoexec.cfg"); }
FString M_GetConfigPath(bool for_reading) { return GetUserFile(GAMENAMELOWERCASE ".ini"); }
FString M_GetDocumentsPath() { return FStringf("%s/", UserBase()); }
FString M_GetScreenshotsPath() { return FStringf("%s/Screenshots", UserBase()); }

FString M_GetSavegamesPath()
{
	return M_GetDocumentsPath() + (netgame ? "Saves/netgame/" : "Saves/");
}

FString M_GetDemoPath() { return M_GetDocumentsPath() + "Demos/"; }

FString M_GetNormalizedPath(const char* path)
{
	char *actualpath = realpath(path, NULL);
	if (!actualpath) return nullptr;
	FString fullpath = actualpath;
	free(actualpath);
	return fullpath;
}
