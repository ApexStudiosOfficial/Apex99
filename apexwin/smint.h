/*
 * smint.h - the Start menu's layouts (startmenu.c and smlayout.c)
 *
 *   SML_STD      Windows 7's (Aero) and XP's (Kid's Toy): startmenu.c
 *   SML_CLASSIC  Windows 95's: a banner and cascading menus (Classic, or chosen in Taskbar Properties)
 *   SML_WIN10    Windows 10's: a rail, the list of apps and tiles (Metro)
 *   SML_WIN11    Windows 11's: search, pinned apps, recommended (Fluent)
 *   SML_WIN8     Windows 8's Start screen: the whole screen, tiles you move and resize (Metro Light and Dark)
 */
#pragma once
enum { SML_STD, SML_CLASSIC, SML_WIN10, SML_WIN11, SML_WIN8 };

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
    /* optional (NULL in the menus that open beside the taskbar) */
    int     (*Screen)(VOID);                                    /* SMSCREEN_*: it covers the whole screen */
    BOOLEAN (*DragBegin)(RECT m, int Id, LONG x, LONG y);       /* the button went down on Id: TRUE = it may be dragged */
    VOID    (*DragMove)(RECT m, LONG x, LONG y);
    BOOLEAN (*DragEnd)(RECT m, LONG x, LONG y);                 /* TRUE: it was dragged, so no click */
    BOOLEAN (*Tick)(RECT m);                                    /* each turn of the loop while open: TRUE = wants frames */
} SM_LAYOUT;
extern const SM_LAYOUT SmClassicLayout, SmWin10Layout, SmWin11Layout, SmWin8Layout;

/* the Start screen's tiles, in [StartMenu] (smlayout.c) */
BOOLEAN SmWin8Setting(PCSTR Key, PCSTR Value);
ULONG   SmWin8WriteSettings(PCHAR Out, ULONG Size);

/* shared by the layouts (startmenu.c) */
int     SmLayoutKind(VOID);
BOOLEAN SmMatch(PCSTR Hay, PCSTR Needle);           /* case-insensitive "contains" */
int     SmRecent(SHORT *Out, int Max);              /* the programs used most */
PCSTR   SmUserName(VOID);
VOID    SmOpenUserFolder(PCWSTR Sub);               /* NULL: the user's own folder */
VOID    SmPowerMenu(LONG x, LONG y);                /* Switch user ... Shut down */
VOID    SmProgramMenu(int Program, LONG x, LONG y); /* Open, Run as administrator, shortcut */
