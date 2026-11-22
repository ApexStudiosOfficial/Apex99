/*
 * smint.h - the Start menu's layouts (startmenu.c and smlayout.c)
 *
 *   SML_STD      Windows 7's (Aero) and XP's (Kid's Toy): startmenu.c
 *   SML_CLASSIC  Windows 95's: a banner and cascading menus (Classic, or chosen in Taskbar Properties)
 *   SML_WIN10    Windows 10's: a rail, the list of apps and tiles (Metro)
 *   SML_WIN11    Windows 11's: search, pinned apps, recommended (Fluent)
 */
#pragma once
enum { SML_STD, SML_CLASSIC, SML_WIN10, SML_WIN11 };

typedef struct _SM_LAYOUT {
    LONG    (*Width)(VOID);
    LONG    (*Height)(VOID);
    VOID    (*Opened)(VOID);
    VOID    (*Paint)(PSURFACE s, RECT m, int Hot, int Pressed);
    int     (*HitTest)(RECT m, LONG x, LONG y);
    VOID    (*Invalidate)(RECT m, int Id);
    BOOLEAN (*Click)(RECT m, int Id);
    BOOLEAN (*Key)(RECT m, PKEY_EVENT k);
    VOID    (*Context)(RECT m, int Id, LONG x, LONG y);
    VOID    (*Wheel)(RECT m, LONG Delta);
    VOID    (*ThumbDown)(RECT m, LONG y);
    VOID    (*ThumbDrag)(RECT m, LONG y);
} SM_LAYOUT;
extern const SM_LAYOUT SmClassicLayout, SmWin10Layout, SmWin11Layout;

/* shared by the layouts (startmenu.c) */
int     SmLayoutKind(VOID);
BOOLEAN SmMatch(PCSTR Hay, PCSTR Needle);           /* case-insensitive "contains" */
int     SmRecent(SHORT *Out, int Max);              /* the programs used most */
PCSTR   SmUserName(VOID);
VOID    SmOpenUserFolder(PCWSTR Sub);               /* NULL: the user's own folder */
VOID    SmPowerMenu(LONG x, LONG y);                /* Switch user ... Shut down */
VOID    SmProgramMenu(int Program, LONG x, LONG y); /* Open, Run as administrator, shortcut */
