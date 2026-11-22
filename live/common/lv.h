/*
 * lv.h - what the Apex Live programs share (Milestone 32), on top of Apex Office's library
 * (office/common: the Ribbon, Backstage, lists, colours, text boxes, files):
 *
 *   the Live header      the slate band with the Apex Live ring, for Setup and the simpler windows
 *   progress bars, scroll bars, star ratings, sliders, tabs
 *   icons                from the program's own folder (installed next to it)
 *   settings             a small "key=value" file per program in Documents\Apex Live
 */
#pragma once
#include "ofc.h"

#define LV_ACCENT      RGB(0, 114, 198)
#define LV_ACCENT_DARK RGB(0, 84, 150)

VOID LvHeader(PSURFACE s, RECT r, PAPXIMAGE Icon, PCSTR Title, PCSTR Sub);
VOID LvRing(PSURFACE s, LONG Cx, LONG Cy, LONG R);                     /* the Apex Live mark */
VOID LvProgress(PSURFACE s, RECT r, ULONG Done, ULONG Total);
VOID LvStars(PSURFACE s, LONG X, LONG Y, int Rating, int Hot);          /* 5 stars, 16 px apart; Hot = hovered star or -1 */
int  LvStarAt(LONG X, LONG Y, LONG Px, LONG Py);                       /* 1..5, or 0 */

/* a vertical scroll bar: Pos/Page/Total in pixels; returns the thumb's rectangle */
RECT LvScrollPaint(PSURFACE s, RECT Bar, LONG Pos, LONG Page, LONG Total, BOOLEAN Hot);
LONG LvScrollDrag(RECT Bar, LONG Page, LONG Total, LONG GrabOffset, LONG Y);   /* the new Pos for the thumb at Y */
LONG LvClamp(LONG v, LONG lo, LONG hi);

/* a horizontal slider: Value Min..Max */
VOID LvSlider(PSURFACE s, RECT r, LONG Value, LONG Min, LONG Max, BOOLEAN Hot, ULONG Fill);
LONG LvSliderValue(RECT r, LONG Min, LONG Max, LONG X);

/* tabs along the top of a panel; returns the tab under (x,y) or -1 when Count < 0 asks */
VOID LvTabs(PSURFACE s, RECT r, PCSTR const *Names, int Count, int Current, int Hot);
int  LvTabAt(RECT r, PCSTR const *Names, int Count, LONG x, LONG y);
RECT LvTabRect(RECT r, PCSTR const *Names, int Count, int i);

PAPXIMAGE LvIcon(PAPEX_PROGRAM_ARGS Args, PCWSTR Name);                /* <program's folder>\Name, or ICONS\Name */

/* settings: Documents\Apex Live\<File> ("Key=Value" lines) */
typedef struct { CHAR Key[32]; CHAR Value[224]; } LV_SETTING;
typedef struct { WCHAR Path[260]; LV_SETTING Items[64]; ULONG Count; } LV_SETTINGS;
VOID   LvSettingsLoad(LV_SETTINGS *S, PCWSTR File);
VOID   LvSettingsSave(LV_SETTINGS *S);
PCSTR  LvGet(LV_SETTINGS *S, PCSTR Key, PCSTR Default);
LONG   LvGetInt(LV_SETTINGS *S, PCSTR Key, LONG Default);
VOID   LvSet(LV_SETTINGS *S, PCSTR Key, PCSTR Value);
VOID   LvSetInt(LV_SETTINGS *S, PCSTR Key, LONG Value);
BOOLEAN LvDataFolder(PCWSTR Sub, PWCHAR Out, ULONG Chars);             /* Documents\Apex Live[\Sub], made if missing */

/* a buffer that grows (for files written out) */
BOOLEAN LvWriteFile(PCWSTR Path, OFC_BUF *B);
