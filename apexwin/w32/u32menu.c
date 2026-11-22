/*
 * u32menu.c - user32: menus and accelerators.
 *
 * A window's menu bar is drawn by the program side at the top of its surface (inside the
 * shell's client area). Opening a menu, or TrackPopupMenu, shows the shell's own popup
 * menu (one level of submenus), built from the HMENU; the choice comes back through the
 * shell window's MenuCommand callback.
 */
#include "w32.h"

typedef struct _W32_MITEM {
    UINT Type, State, Id;
    HMENU Sub;
    PWCHAR Text;
    ULONG_PTR Data;
    HBITMAP Bitmap;
} W32_MITEM;

typedef struct _W32_MENU {
    ULONG Pid;
    BOOLEAN Popup, Used;
    W32_MITEM *Items;
    ULONG Count, Cap;
    HMENU Handle;
    DWORD MenuData, Style;
    UINT DefaultItem;
} W32_MENU, *PW32_MENU;

#define MENU_MAX 2048
static PW32_MENU Menus[MENU_MAX];
static USHORT MenuGens[MENU_MAX];
static FAST_MUTEX MenuLock;
static HMENU SysMenu;

#define MFS_DISABLED_ALL (MF_GRAYED | MF_DISABLED)
#define MFT_SEP 0x800
#define MFT_OWNERDRAW 0x100
#define MFT_RIGHTJUST 0x4000

static PW32_MENU M(HMENU h)
{
    ULONG v = (ULONG)(ULONG_PTR)h, i = v & 0xFFFF;
    if (!i || i >= MENU_MAX || (v >> 16) != (0x8000u | MenuGens[i])) return NULL;
    return Menus[i];
}

static HMENU NewMenu(BOOLEAN Popup)
{
    PW32_MENU m = ExAllocatePoolZero(NonPagedPool, sizeof(W32_MENU), 'nM23');
    if (!m) return NULL;
    m->Popup = Popup;
    PW32_PROCESS P = W32CurrentProcess();
    m->Pid = P ? P->Pid : 0;
    m->DefaultItem = (UINT)-1;
    ExAcquireFastMutex(&MenuLock);
    for (ULONG i = 1; i < MENU_MAX; i++)
        if (!Menus[i]) {
            Menus[i] = m;
            MenuGens[i] = (USHORT)((MenuGens[i] + 1) & 0x7FFF);
            m->Handle = (HMENU)(ULONG_PTR)(((0x8000u | MenuGens[i]) << 16) | i);
            ExReleaseFastMutex(&MenuLock);
            return m->Handle;
        }
    ExReleaseFastMutex(&MenuLock);
    ExFreePool(m);
    return NULL;
}

static VOID FreeMenu(PW32_MENU m, BOOLEAN Subs)
{
    for (ULONG i = 0; i < m->Count; i++) {
        if (m->Items[i].Text) ExFreePool(m->Items[i].Text);
        if (Subs && m->Items[i].Sub) { PW32_MENU s = M(m->Items[i].Sub); if (s && s != m) FreeMenu(s, TRUE); }
    }
    if (m->Items) ExFreePool(m->Items);
    ULONG i = (ULONG)(ULONG_PTR)m->Handle & 0xFFFF;
    ExAcquireFastMutex(&MenuLock);
    if (Menus[i] == m) Menus[i] = NULL;
    ExReleaseFastMutex(&MenuLock);
    ExFreePool(m);
}

VOID W32FreeProcessMenus(ULONG Pid)
{
    for (ULONG i = 1; i < MENU_MAX; i++) {
        PW32_MENU m = Menus[i];
        if (m && m->Pid == Pid) FreeMenu(m, FALSE);
    }
}

HMENU WINAPI user32_CreateMenu(VOID) { return NewMenu(FALSE); }
HMENU WINAPI user32_CreatePopupMenu(VOID) { return NewMenu(TRUE); }
BOOL WINAPI user32_DestroyMenu(HMENU h) { PW32_MENU m = M(h); if (!m || h == SysMenu) return m != NULL; FreeMenu(m, TRUE); return TRUE; }
BOOL WINAPI user32_IsMenu(HMENU h) { return M(h) != NULL; }

/* ------------------------------------------------------------ items */
static PWCHAR DupText(LPCWSTR s)
{
    if (!s || (ULONG_PTR)s < 0x10000) return NULL;
    ULONG n = (ULONG)wcslen(s);
    PWCHAR t = ExAllocatePoolWithTag(NonPagedPool, (n + 1) * sizeof(WCHAR), 'tM23');
    if (t) { memcpy(t, s, n * sizeof(WCHAR)); t[n] = 0; }
    return t;
}

static BOOLEAN Grow(PW32_MENU m)
{
    if (m->Count < m->Cap) return TRUE;
    ULONG cap = m->Cap ? m->Cap * 2 : 8;
    W32_MITEM *n = ExAllocatePoolZero(NonPagedPool, cap * sizeof(W32_MITEM), 'iM23');
    if (!n) return FALSE;
    if (m->Items) { memcpy(n, m->Items, m->Count * sizeof(W32_MITEM)); ExFreePool(m->Items); }
    m->Items = n;
    m->Cap = cap;
    return TRUE;
}

/* the item for a command id (searching submenus) or a position */
static W32_MITEM *Find(PW32_MENU m, UINT Item, UINT Flags, PW32_MENU *Owner, ULONG *Pos)
{
    if (!m) return NULL;
    if (Flags & MF_BYPOSITION) {
        if (Item >= m->Count) return NULL;
        if (Owner) *Owner = m;
        if (Pos) *Pos = Item;
        return &m->Items[Item];
    }
    for (ULONG i = 0; i < m->Count; i++) {
        if (!m->Items[i].Sub && m->Items[i].Id == Item && !(m->Items[i].Type & MFT_SEP)) { if (Owner) *Owner = m; if (Pos) *Pos = i; return &m->Items[i]; }
        if (m->Items[i].Sub) {
            PW32_MENU s = M(m->Items[i].Sub);
            W32_MITEM *r = s && s != m ? Find(s, Item, Flags, Owner, Pos) : NULL;
            if (r) return r;
            if (m->Items[i].Id == Item) { if (Owner) *Owner = m; if (Pos) *Pos = i; return &m->Items[i]; }
        }
    }
    return NULL;
}

static VOID SetItem(W32_MITEM *it, UINT Flags, UINT_PTR Id, LPCWSTR Text)
{
    if (it->Text) { ExFreePool(it->Text); it->Text = NULL; }
    it->Type = 0;
    it->State = Flags & (MF_GRAYED | MF_DISABLED | MF_CHECKED | MF_HILITE | MF_DEFAULT);
    if (Flags & MF_SEPARATOR) it->Type |= MFT_SEP;
    if (Flags & MF_OWNERDRAW) { it->Type |= MFT_OWNERDRAW; it->Data = (ULONG_PTR)Text; }
    if (Flags & MF_BITMAP) it->Bitmap = (HBITMAP)Text;
    if (Flags & MF_MENUBARBREAK) it->Type |= MF_MENUBARBREAK;
    if (Flags & MF_MENUBREAK) it->Type |= MF_MENUBREAK;
    if (Flags & MF_RIGHTJUSTIFY) it->Type |= MFT_RIGHTJUST;
    if (Flags & MF_POPUP) { it->Sub = (HMENU)Id; it->Id = (UINT)Id; PW32_MENU s = M(it->Sub); if (s) s->Popup = TRUE; }
    else { it->Sub = NULL; it->Id = (UINT)Id; }
    if (!(Flags & (MF_SEPARATOR | MF_OWNERDRAW | MF_BITMAP))) it->Text = DupText(Text);
}

static BOOL InsertI(HMENU h, UINT Pos, UINT Flags, UINT_PTR Id, LPCWSTR Text, BOOLEAN Append)
{
    PW32_MENU m = M(h);
    if (!m || !Grow(m)) return FALSE;
    ULONG at = m->Count;
    if (!Append) {
        if (Flags & MF_BYPOSITION) at = Pos == (UINT)-1 || Pos > m->Count ? m->Count : Pos;
        else {
            PW32_MENU owner = NULL;
            ULONG p;
            if (Find(m, Pos, 0, &owner, &p) && owner) { m = owner; if (!Grow(m)) return FALSE; at = p; }
        }
    }
    memmove(&m->Items[at + 1], &m->Items[at], (m->Count - at) * sizeof(W32_MITEM));
    memset(&m->Items[at], 0, sizeof(W32_MITEM));
    m->Count++;
    SetItem(&m->Items[at], Flags, Id, Text);
    return TRUE;
}

BOOL WINAPI user32_AppendMenuW(HMENU h, UINT Flags, UINT_PTR Id, LPCWSTR Text) { return InsertI(h, 0, Flags, Id, Text, TRUE); }
BOOL WINAPI user32_InsertMenuW(HMENU h, UINT Pos, UINT Flags, UINT_PTR Id, LPCWSTR Text) { return InsertI(h, Pos, Flags, Id, Text, FALSE); }
static LPCWSTR TextA(UINT Flags, LPCSTR s, PWCHAR buf, ULONG n)
{
    if ((Flags & (MF_OWNERDRAW | MF_BITMAP | MF_SEPARATOR)) || !s || (ULONG_PTR)s < 0x10000) return (LPCWSTR)s;
    W32AtoW(buf, n, s, -1);
    return buf;
}
BOOL WINAPI user32_AppendMenuA(HMENU h, UINT Flags, UINT_PTR Id, LPCSTR Text) { WCHAR b[256]; return InsertI(h, 0, Flags, Id, TextA(Flags, Text, b, 256), TRUE); }
BOOL WINAPI user32_InsertMenuA(HMENU h, UINT Pos, UINT Flags, UINT_PTR Id, LPCSTR Text) { WCHAR b[256]; return InsertI(h, Pos, Flags, Id, TextA(Flags, Text, b, 256), FALSE); }
BOOL WINAPI user32_ModifyMenuW(HMENU h, UINT Pos, UINT Flags, UINT_PTR Id, LPCWSTR Text)
{
    W32_MITEM *it = Find(M(h), Pos, Flags, NULL, NULL);
    if (!it) return FALSE;
    SetItem(it, Flags, Id, Text);
    return TRUE;
}
BOOL WINAPI user32_ModifyMenuA(HMENU h, UINT Pos, UINT Flags, UINT_PTR Id, LPCSTR Text) { WCHAR b[256]; return user32_ModifyMenuW(h, Pos, Flags, Id, TextA(Flags, Text, b, 256)); }

static BOOL RemoveI(HMENU h, UINT Pos, UINT Flags, BOOLEAN Delete)
{
    PW32_MENU owner = NULL;
    ULONG p;
    W32_MITEM *it = Find(M(h), Pos, Flags, &owner, &p);
    if (!it || !owner) return FALSE;
    if (it->Text) ExFreePool(it->Text);
    if (Delete && it->Sub) user32_DestroyMenu(it->Sub);
    memmove(&owner->Items[p], &owner->Items[p + 1], (owner->Count - p - 1) * sizeof(W32_MITEM));
    owner->Count--;
    return TRUE;
}
BOOL WINAPI user32_RemoveMenu(HMENU h, UINT Pos, UINT Flags) { return RemoveI(h, Pos, Flags, FALSE); }
BOOL WINAPI user32_DeleteMenu(HMENU h, UINT Pos, UINT Flags) { return RemoveI(h, Pos, Flags, TRUE); }

int WINAPI user32_GetMenuItemCount(HMENU h) { PW32_MENU m = M(h); return m ? (int)m->Count : -1; }
UINT WINAPI user32_GetMenuItemID(HMENU h, int Pos)
{
    PW32_MENU m = M(h);
    if (!m || Pos < 0 || (ULONG)Pos >= m->Count) return (UINT)-1;
    return m->Items[Pos].Sub ? (UINT)-1 : m->Items[Pos].Id;
}
HMENU WINAPI user32_GetSubMenu(HMENU h, int Pos)
{
    PW32_MENU m = M(h);
    if (!m || Pos < 0 || (ULONG)Pos >= m->Count) return NULL;
    return m->Items[Pos].Sub;
}
UINT WINAPI user32_GetMenuState(HMENU h, UINT Item, UINT Flags)
{
    W32_MITEM *it = Find(M(h), Item, Flags, NULL, NULL);
    if (!it) return (UINT)-1;
    UINT s = it->State | (it->Type & (MFT_SEP | MF_MENUBARBREAK | MF_MENUBREAK | MFT_OWNERDRAW));
    if (it->Sub) { PW32_MENU sm = M(it->Sub); s = (s & 0xFF) | MF_POPUP | ((sm ? sm->Count : 0) << 8); }
    return s;
}
int WINAPI user32_GetMenuStringW(HMENU h, UINT Item, LPWSTR Out, int Max, UINT Flags)
{
    W32_MITEM *it = Find(M(h), Item, Flags, NULL, NULL);
    if (!it) return 0;
    LPCWSTR t = it->Text ? it->Text : L"";
    if (!Out || Max <= 0) return (int)wcslen(t);
    wcsncpy(Out, t, Max - 1);
    Out[Max - 1] = 0;
    return (int)wcslen(Out);
}
int WINAPI user32_GetMenuStringA(HMENU h, UINT Item, LPSTR Out, int Max, UINT Flags)
{
    WCHAR w[256];
    int n = user32_GetMenuStringW(h, Item, w, 256, Flags);
    if (!Out || Max <= 0) return n;
    W32WtoA(Out, Max, w, -1);
    return (int)strlen(Out);
}
DWORD WINAPI user32_CheckMenuItem(HMENU h, UINT Item, UINT Flags)
{
    W32_MITEM *it = Find(M(h), Item, Flags, NULL, NULL);
    if (!it) return (DWORD)-1;
    DWORD old = it->State & MF_CHECKED;
    if (Flags & MF_CHECKED) it->State |= MF_CHECKED; else it->State &= ~MF_CHECKED;
    return old;
}
BOOL WINAPI user32_EnableMenuItem(HMENU h, UINT Item, UINT Flags)
{
    W32_MITEM *it = Find(M(h), Item, Flags, NULL, NULL);
    if (!it) return (BOOL)-1;
    BOOL old = it->State & MFS_DISABLED_ALL;
    it->State = (it->State & ~MFS_DISABLED_ALL) | (Flags & MFS_DISABLED_ALL);
    return old;
}
BOOL WINAPI user32_CheckMenuRadioItem(HMENU h, UINT First, UINT Last, UINT Check, UINT Flags)
{
    PW32_MENU owner = NULL;
    ULONG p0, p1;
    if (!Find(M(h), First, Flags, &owner, &p0) || !owner) return FALSE;
    PW32_MENU o2 = NULL;
    if (!Find(M(h), Last, Flags, &o2, &p1) || o2 != owner) return FALSE;
    ULONG pc = (ULONG)-1;
    if (Flags & MF_BYPOSITION) pc = Check;
    else { PW32_MENU o3 = NULL; ULONG p; if (Find(M(h), Check, Flags, &o3, &p) && o3 == owner) pc = p; }
    for (ULONG i = MIN(p0, p1); i <= MAX(p0, p1) && i < owner->Count; i++) {
        if (i == pc) { owner->Items[i].State |= MF_CHECKED; owner->Items[i].Type |= MFT_RADIOCHECK; }
        else owner->Items[i].State &= ~MF_CHECKED;
    }
    return TRUE;
}
BOOL WINAPI user32_HiliteMenuItem(HWND w, HMENU h, UINT Item, UINT Flags) { UNREFERENCED_PARAMETER(w); W32_MITEM *it = Find(M(h), Item, Flags, NULL, NULL); if (!it) return FALSE; if (Flags & MF_HILITE) it->State |= MF_HILITE; else it->State &= ~MF_HILITE; return TRUE; }
BOOL WINAPI user32_SetMenuDefaultItem(HMENU h, UINT Item, UINT ByPos)
{
    PW32_MENU m = M(h);
    if (!m) return FALSE;
    for (ULONG i = 0; i < m->Count; i++) m->Items[i].State &= ~MF_DEFAULT;
    if (Item == (UINT)-1) return TRUE;
    W32_MITEM *it = Find(m, Item, ByPos ? MF_BYPOSITION : 0, NULL, NULL);
    if (it) it->State |= MF_DEFAULT;
    return it != NULL;
}
UINT WINAPI user32_GetMenuDefaultItem(HMENU h, UINT ByPos, UINT Flags)
{
    UNREFERENCED_PARAMETER(Flags);
    PW32_MENU m = M(h);
    if (!m) return (UINT)-1;
    for (ULONG i = 0; i < m->Count; i++) if (m->Items[i].State & MF_DEFAULT) return ByPos ? i : m->Items[i].Id;
    return (UINT)-1;
}
BOOL WINAPI user32_SetMenuItemBitmaps(HMENU h, UINT i, UINT f, HBITMAP a, HBITMAP b) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b); return TRUE; }
LONG WINAPI user32_GetMenuCheckMarkDimensions(VOID) { return MAKELONG(13, 13); }
BOOL WINAPI user32_GetMenuInfo(HMENU h, PVOID mi) { UNREFERENCED_PARAMETER(h); if (mi) memset((PUCHAR)mi + 4, 0, 24); return TRUE; }
BOOL WINAPI user32_SetMenuInfo(HMENU h, const VOID *mi) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(mi); return TRUE; }
DWORD WINAPI user32_GetMenuContextHelpId(HMENU h) { UNREFERENCED_PARAMETER(h); return 0; }
BOOL WINAPI user32_SetMenuContextHelpId(HMENU h, DWORD i) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(i); return TRUE; }
BOOL WINAPI user32_EndMenu(VOID) { return TRUE; }

/* MENUITEMINFO */
typedef struct {
    UINT cbSize, fMask, fType, fState, wID;
    HMENU hSubMenu;
    HBITMAP hbmpChecked, hbmpUnchecked;
    ULONG_PTR dwItemData;
    LPWSTR dwTypeData;
    UINT cch;
    HBITMAP hbmpItem;
} MENUITEMINFOW;

static BOOL GetInfo(W32_MITEM *it, MENUITEMINFOW *mi, BOOLEAN Unicode)
{
    if (!it || !mi) return FALSE;
    if (mi->fMask & (MIIM_TYPE | MIIM_FTYPE)) mi->fType = it->Type & ~0u;
    if (mi->fMask & MIIM_STATE) mi->fState = it->State;
    if (mi->fMask & MIIM_ID) mi->wID = it->Id;
    if (mi->fMask & MIIM_SUBMENU) mi->hSubMenu = it->Sub;
    if (mi->fMask & MIIM_DATA) mi->dwItemData = it->Data;
    if (mi->fMask & MIIM_BITMAP) mi->hbmpItem = it->Bitmap;
    if (mi->fMask & (MIIM_TYPE | MIIM_STRING)) {
        LPCWSTR t = it->Text ? it->Text : L"";
        UINT len = (UINT)wcslen(t);
        if (mi->dwTypeData && mi->cch) {
            if (Unicode) { wcsncpy(mi->dwTypeData, t, mi->cch - 1); mi->dwTypeData[mi->cch - 1] = 0; }
            else W32WtoA((PCHAR)mi->dwTypeData, mi->cch, t, -1);
        }
        mi->cch = len;
    }
    return TRUE;
}
static BOOL SetInfo(W32_MITEM *it, const MENUITEMINFOW *mi, BOOLEAN Unicode)
{
    if (!it || !mi) return FALSE;
    if (mi->fMask & (MIIM_TYPE | MIIM_FTYPE)) {
        it->Type = mi->fType;
        if ((mi->fMask & MIIM_TYPE) && !(mi->fType & (MFT_SEP | MF_BITMAP | MFT_OWNERDRAW))) {
            if (it->Text) ExFreePool(it->Text);
            if (Unicode) it->Text = DupText(mi->dwTypeData);
            else { WCHAR b[256]; W32AtoW(b, 256, (LPCSTR)mi->dwTypeData, -1); it->Text = mi->dwTypeData ? DupText(b) : NULL; }
        }
    }
    if (mi->fMask & MIIM_STRING) {
        if (it->Text) ExFreePool(it->Text);
        if (Unicode) it->Text = DupText(mi->dwTypeData);
        else { WCHAR b[256]; W32AtoW(b, 256, (LPCSTR)mi->dwTypeData, -1); it->Text = mi->dwTypeData ? DupText(b) : NULL; }
    }
    if (mi->fMask & MIIM_STATE) it->State = mi->fState;
    if (mi->fMask & MIIM_ID) it->Id = mi->wID;
    if (mi->fMask & MIIM_SUBMENU) { it->Sub = mi->hSubMenu; PW32_MENU s = M(it->Sub); if (s) s->Popup = TRUE; }
    if (mi->fMask & MIIM_DATA) it->Data = mi->dwItemData;
    if (mi->fMask & MIIM_BITMAP) it->Bitmap = mi->hbmpItem;
    return TRUE;
}
BOOL WINAPI user32_GetMenuItemInfoW(HMENU h, UINT Item, BOOL ByPos, MENUITEMINFOW *mi) { return GetInfo(Find(M(h), Item, ByPos ? MF_BYPOSITION : 0, NULL, NULL), mi, TRUE); }
BOOL WINAPI user32_GetMenuItemInfoA(HMENU h, UINT Item, BOOL ByPos, MENUITEMINFOW *mi) { return GetInfo(Find(M(h), Item, ByPos ? MF_BYPOSITION : 0, NULL, NULL), mi, FALSE); }
BOOL WINAPI user32_SetMenuItemInfoW(HMENU h, UINT Item, BOOL ByPos, const MENUITEMINFOW *mi) { return SetInfo(Find(M(h), Item, ByPos ? MF_BYPOSITION : 0, NULL, NULL), mi, TRUE); }
BOOL WINAPI user32_SetMenuItemInfoA(HMENU h, UINT Item, BOOL ByPos, const MENUITEMINFOW *mi) { return SetInfo(Find(M(h), Item, ByPos ? MF_BYPOSITION : 0, NULL, NULL), mi, FALSE); }
static BOOL InsertInfo(HMENU h, UINT Item, BOOL ByPos, const MENUITEMINFOW *mi, BOOLEAN Unicode)
{
    if (!InsertI(h, Item, (ByPos ? MF_BYPOSITION : 0) | MF_STRING, 0, L"", FALSE)) return FALSE;
    PW32_MENU m = M(h);
    /* find what was inserted: the item now at that place */
    ULONG at = m->Count - 1;
    if (ByPos && Item < m->Count - 1) at = Item;
    else if (!ByPos) {
        PW32_MENU owner = NULL;
        ULONG p;
        if (Find(m, Item, 0, &owner, &p) && owner && p > 0) { m = owner; at = p - 1; }
    }
    MENUITEMINFOW full = *mi;
    if (!(full.fMask & (MIIM_TYPE | MIIM_FTYPE))) { full.fMask |= MIIM_FTYPE; full.fType = 0; }
    return SetInfo(&m->Items[at], &full, Unicode);
}
BOOL WINAPI user32_InsertMenuItemW(HMENU h, UINT Item, BOOL ByPos, const MENUITEMINFOW *mi) { return InsertInfo(h, Item, ByPos, mi, TRUE); }
BOOL WINAPI user32_InsertMenuItemA(HMENU h, UINT Item, BOOL ByPos, const MENUITEMINFOW *mi) { return InsertInfo(h, Item, ByPos, mi, FALSE); }

HMENU WINAPI user32_GetSystemMenu(HWND h, BOOL Revert)
{
    UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(Revert);
    if (!M(SysMenu)) {
        SysMenu = NewMenu(TRUE);
        PW32_MENU m = M(SysMenu);
        if (m) m->Pid = 0;
        user32_AppendMenuW(SysMenu, MF_STRING, SC_RESTORE, L"&Restore");
        user32_AppendMenuW(SysMenu, MF_STRING, SC_MOVE, L"&Move");
        user32_AppendMenuW(SysMenu, MF_STRING, SC_SIZE, L"&Size");
        user32_AppendMenuW(SysMenu, MF_STRING, SC_MINIMIZE, L"Mi&nimize");
        user32_AppendMenuW(SysMenu, MF_STRING, SC_MAXIMIZE, L"Ma&ximize");
        user32_AppendMenuW(SysMenu, MF_SEPARATOR, 0, NULL);
        user32_AppendMenuW(SysMenu, MF_STRING, SC_CLOSE, L"&Close\tAlt+F4");
    }
    return SysMenu;
}

/* ------------------------------------------------------------ menu resources */
static const UCHAR *ParseMenu(HMENU h, const UCHAR *p, const UCHAR *end, int Depth)
{
    for (;;) {
        if (p + 2 > end || Depth > 8) return end;
        WORD flags = *(const WORD *)p;
        p += 2;
        WORD id = 0;
        if (!(flags & MF_POPUP)) { id = *(const WORD *)p; p += 2; }
        LPCWSTR text = (LPCWSTR)p;
        p += (wcslen(text) + 1) * 2;
        if (flags & MF_POPUP) {
            HMENU sub = user32_CreatePopupMenu();
            p = ParseMenu(sub, p, end, Depth + 1);
            user32_AppendMenuW(h, (flags & ~MF_END) | MF_POPUP, (UINT_PTR)sub, text);
        } else if (!id && !text[0] && !(flags & ~MF_END)) user32_AppendMenuW(h, MF_SEPARATOR, 0, NULL);
        else user32_AppendMenuW(h, flags & ~MF_END & ~MF_POPUP, id, text);
        if (flags & MF_END) return p;
    }
}

static const UCHAR *ParseMenuEx(HMENU h, const UCHAR *p, const UCHAR *end, int Depth)
{
    for (;;) {
        if (p + 14 > end || Depth > 8) return end;
        DWORD type = *(const DWORD *)p, state = *(const DWORD *)(p + 4);
        UINT id = *(const DWORD *)(p + 8);
        WORD res = *(const WORD *)(p + 12);
        LPCWSTR text = (LPCWSTR)(p + 14);
        p += 14 + (wcslen(text) + 1) * 2;
        p = (const UCHAR *)(((ULONG_PTR)p + 3) & ~3u);
        MENUITEMINFOW mi;
        memset(&mi, 0, sizeof(mi));
        mi.cbSize = sizeof(mi);
        mi.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_STRING;
        mi.fType = type;
        mi.fState = state;
        mi.wID = id;
        mi.dwTypeData = (LPWSTR)text;
        if (type & MFT_SEP) mi.fMask &= ~MIIM_STRING;
        if (res & 1) {
            p += 4;                                     /* the help id */
            HMENU sub = user32_CreatePopupMenu();
            p = ParseMenuEx(sub, p, end, Depth + 1);
            mi.fMask |= MIIM_SUBMENU;
            mi.hSubMenu = sub;
        }
        user32_InsertMenuItemW(h, (UINT)-1, TRUE, &mi);
        if (res & 0x80) return p;
    }
}

HMENU WINAPI user32_LoadMenuIndirectW(const VOID *Template)
{
    const UCHAR *p = Template;
    if (!p) return NULL;
    WORD ver = *(const WORD *)p, off = *(const WORD *)(p + 2);
    HMENU h = user32_CreateMenu();
    if (ver == 1) ParseMenuEx(h, p + 4 + off, p + 0x100000, 0);
    else ParseMenu(h, p + 4 + off, p + 0x100000, 0);
    return h;
}
HMENU WINAPI user32_LoadMenuIndirectA(const VOID *t) { return user32_LoadMenuIndirectW(t); }
HMENU WINAPI user32_LoadMenuW(HINSTANCE Inst, LPCWSTR Name)
{
    PW32_MODULE m = W32ModuleFromHandle(Inst);
    ULONG size;
    PVOID p = m ? W32ResourceFind(m, Name, MAKEINTRESOURCEW(4), 0, &size) : NULL;
    if (!p) { W32SetLastError(ERROR_RESOURCE_NAME_NOT_FOUND); return NULL; }
    return user32_LoadMenuIndirectW(p);
}
HMENU WINAPI user32_LoadMenuA(HINSTANCE Inst, LPCSTR Name)
{
    if ((ULONG_PTR)Name < 0x10000) return user32_LoadMenuW(Inst, (LPCWSTR)Name);
    WCHAR w[128];
    W32AtoW(w, 128, Name, -1);
    return user32_LoadMenuW(Inst, w);
}

/* ------------------------------------------------------------ text for the shell's menus */
/* "&File\tCtrl+O" -> "File\tCtrl+O" in UTF-8 (the mnemonic marker goes) */
static VOID MenuUtf8(LPCWSTR t, PCHAR Out, ULONG Size)
{
    WCHAR clean[256];
    ULONG k = 0;
    for (ULONG i = 0; t && t[i] && k < 255; i++) {
        if (t[i] == L'&') { if (t[i + 1] == L'&') { clean[k++] = L'&'; i++; } continue; }
        clean[k++] = t[i];
    }
    clean[k] = 0;
    W32Utf8FromW(Out, Size, clean);
}

static WCHAR Mnemonic(LPCWSTR t)
{
    for (ULONG i = 0; t && t[i]; i++)
        if (t[i] == L'&') { if (t[i + 1] == L'&') { i++; continue; } WCHAR c = t[i + 1]; return c >= L'a' && c <= L'z' ? c - 32 : c; }
    return 0;
}

/* ------------------------------------------------------------ the menu bar */
#define BAR_PAD 9

LONG W32MenuBarHeight(PW32_WND w)
{
    return w && w->Menu && M(w->Menu) && !(w->Style & WS_CHILD) ? W32GetSystemMetrics(15) : 0;
}

/* where each item of the bar is, in surface coordinates */
static ULONG BarLayout(PW32_WND w, RECT *Rects, ULONG Max)
{
    PW32_MENU m = M(w->Menu);
    if (!m) return 0;
    LONG x = 4, h = W32MenuBarHeight(w);
    ULONG n = 0;
    for (ULONG i = 0; i < m->Count && n < Max; i++) {
        CHAR u[256];
        MenuUtf8(m->Items[i].Text, u, sizeof(u));
        LONG tw = FontMeasure(Apxw.FontUi, u);
        Rects[n++] = (RECT){ x, 0, x + tw + 2 * BAR_PAD, h };
        x += tw + 2 * BAR_PAD;
    }
    return n;
}

static int BarOpen = -1;               /* the bar item whose menu is showing (one at a time: one desktop) */

VOID W32DrawMenuBar(PW32_WND w)
{
    if (!w || !w->Top) return;
    W32_TOPWIN *t = w->Top;
    PSURFACE s = t->Surface;
    LONG h = W32MenuBarHeight(w);
    if (h != t->MenuBarH) {
        /* the bar came or went: the client area moves */
        W32SetWindowRect(w, w->Rect, TRUE);
        s = t->Surface;
        h = t->MenuBarH;
    }
    if (!s || !h) return;
    PW32_MENU m = M(w->Menu);
    RECT bar = { 0, 0, s->Width, h };
    GdiSetClip(s, &bar);
    ULONG bg = GdiColor(NULL, W32SysColor(COLOR_MENU)) | 0xFF000000u;
    GdiFillRect(s, bar, bg);
    GdiFillRect(s, (RECT){ 0, h - 1, s->Width, h }, 0xFFDADADAu);
    RECT r[64];
    ULONG n = BarLayout(w, r, 64);
    for (ULONG i = 0; i < n && m; i++) {
        W32_MITEM *it = &m->Items[i];
        BOOLEAN dis = (it->State & MFS_DISABLED_ALL) != 0;
        if ((int)i == BarOpen && t->MenuWaiting) {
            RECT hr = { r[i].left, r[i].top + 1, r[i].right, r[i].bottom - 2 };
            GdiFillRect(s, hr, ShColors.Accent | 0xFF000000u);
        }
        CHAR u[256];
        MenuUtf8(it->Text, u, sizeof(u));
        ULONG fg = dis ? 0xFF9A9A9Au : ((int)i == BarOpen && t->MenuWaiting) ? 0xFFFFFFFFu : (GdiColor(NULL, W32SysColor(COLOR_MENUTEXT)) | 0xFF000000u);
        LONG base = (h + Apxw.FontUi->Ascent - Apxw.FontUi->Descent) / 2;
        if (Apxw.FontUi->Descent < 0) base = (h + Apxw.FontUi->Ascent + Apxw.FontUi->Descent) / 2;
        FontDraw(s, Apxw.FontUi, r[i].left + BAR_PAD, base, u, fg);
    }
    GdiSetClip(s, NULL);
    W32SurfaceDirty(w, bar);
}

BOOL WINAPI user32_DrawMenuBar(HWND h)
{
    PW32_WND w = W32Wnd(h);
    if (!w) return FALSE;
    W32DrawMenuBar(w);
    return TRUE;
}

/* ------------------------------------------------------------ showing a menu */
typedef struct { W32_TOPWIN *Top; SH_MENU_ITEM *Items; ULONG Count; LONG X, Y; } SHOWRQ;
static VOID ShowOnDesktop(PVOID Ctx)
{
    SHOWRQ *r = Ctx;
    ShShowPopupMenu(&r->Top->Win, r->Items, r->Count, r->X, r->Y);
    r->Top->MenuShown = TRUE;
}

/* items for the shell (one level of submenus); the strings follow the array */
static ULONG Build(PW32_MENU m, SH_MENU_ITEM *Out, ULONG Max, PCHAR *Pool, PCHAR PoolEnd, int Depth)
{
    ULONG n = 0;
    for (ULONG i = 0; i < m->Count && n < Max; i++) {
        W32_MITEM *it = &m->Items[i];
        SH_MENU_ITEM *o = &Out[n];
        memset(o, 0, sizeof(*o));
        if (it->Type & MFT_SEP) { n++; continue; }
        CHAR u[256];
        if (it->Type & MFT_OWNERDRAW) strcpy(u, "(item)");
        else if (it->Bitmap && !it->Text) strcpy(u, "(picture)");
        else MenuUtf8(it->Text, u, sizeof(u));
        ULONG len = (ULONG)strlen(u) + 1;
        if (*Pool + len > PoolEnd) break;
        memcpy(*Pool, u, len);
        o->Text = *Pool;
        *Pool += len;
        o->Command = (int)it->Id;
        o->Disabled = (it->State & MFS_DISABLED_ALL) != 0;
        o->Checked = (it->State & MF_CHECKED) != 0;
        o->Radio = (it->Type & MFT_RADIOCHECK) != 0;
        o->Bold = (it->State & MF_DEFAULT) != 0;
        if (it->Sub) {
            o->Command = 0;
            PW32_MENU s = M(it->Sub);
            if (s && Depth == 0) {
                /* the submenu's items go after this level's, in the same block */
                SH_MENU_ITEM *sub = ExAllocatePoolZero(NonPagedPool, 48 * sizeof(SH_MENU_ITEM), 'sM23');
                if (sub) {
                    o->SubCount = Build(s, sub, 48, Pool, PoolEnd, 1);
                    o->Sub = sub;
                }
            } else o->Disabled = TRUE;
        }
        n++;
    }
    return n;
}
static VOID FreeBuilt(SH_MENU_ITEM *Items, ULONG n)
{
    for (ULONG i = 0; i < n; i++) if (Items[i].Sub) ExFreePool((PVOID)Items[i].Sub);
}

VOID W32ProcessSentMessages(VOID);

int W32TrackPopupMenu(HMENU hm, UINT Flags, int x, int y, PW32_WND Owner, BOOLEAN ReturnCmd)
{
    PW32_MENU m = M(hm);
    PW32_WND top = W32TopOf(Owner);
    if (!m || !top || !top->Top) return 0;
    W32_TOPWIN *t = top->Top;
    if (t->MenuWaiting) return 0;
    /* the program fills in its menu now */
    if (!(Flags & TPM_NONOTIFY)) {
        W32SendMessage(Owner, WM_INITMENUPOPUP, (WPARAM)hm, 0, TRUE);
        for (ULONG i = 0; i < m->Count; i++) if (m->Items[i].Sub) W32SendMessage(Owner, WM_INITMENUPOPUP, (WPARAM)m->Items[i].Sub, i, TRUE);
    }
    SH_MENU_ITEM *items = ExAllocatePoolZero(NonPagedPool, 48 * sizeof(SH_MENU_ITEM) + 16384, 'pM23');
    if (!items) return 0;
    PCHAR pool = (PCHAR)(items + 48), poolEnd = pool + 16384;
    ULONG n = Build(m, items, 48, &pool, poolEnd, 0);
    if (!n) { ExFreePool(items); return 0; }
    t->MenuResult = 0;
    t->MenuShown = FALSE;
    t->MenuWaiting = TRUE;
    SHOWRQ rq = { t, items, n, x, y };
    W32OnDesktop(ShowOnDesktop, &rq);
    /* until a choice or the menu closes */
    while (t->MenuWaiting && W32WndNoErr(top->Handle)) {
        if (t->MenuShown && !ShPopupMenuOpen()) break;
        W32ProcessSentMessages();
        KeSleepMs(15);
        W32CheckExit();
    }
    int cmd = t->MenuWaiting ? 0 : t->MenuResult;
    if (t->MenuWaiting) { t->MenuWaiting = FALSE; }
    FreeBuilt(items, n);
    ExFreePool(items);
    if (cmd && !ReturnCmd) W32PostMessage(Owner, Owner->Handle, Owner == top && hm == SysMenu ? WM_SYSCOMMAND : WM_COMMAND, (WPARAM)(UINT)cmd, 0);
    return cmd;
}

BOOL WINAPI user32_TrackPopupMenuEx(HMENU hm, UINT Flags, int x, int y, HWND h, PVOID tpm)
{
    UNREFERENCED_PARAMETER(tpm);
    PW32_WND w = W32Wnd(h);
    if (!w) return FALSE;
    int r = W32TrackPopupMenu(hm, Flags, x, y, w, (Flags & TPM_RETURNCMD) != 0);
    return (Flags & TPM_RETURNCMD) ? r : TRUE;
}
BOOL WINAPI user32_TrackPopupMenu(HMENU hm, UINT Flags, int x, int y, int r, HWND h, const RECT *rc)
{
    UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(rc);
    return user32_TrackPopupMenuEx(hm, Flags, x, y, h, NULL);
}

/* a click on the bar (x, y in surface coordinates) */
VOID W32MenuBarClick(PW32_WND w, LONG x, LONG y)
{
    UNREFERENCED_PARAMETER(y);
    PW32_MENU m = M(w->Menu);
    if (!m || !w->Top) return;
    RECT r[64];
    ULONG n = BarLayout(w, r, 64);
    for (ULONG i = 0; i < n; i++) {
        if (x < r[i].left || x >= r[i].right) continue;
        W32_MITEM *it = &m->Items[i];
        if (it->State & MFS_DISABLED_ALL) return;
        W32SendMessage(w, WM_INITMENU, (WPARAM)w->Menu, 0, TRUE);
        if (!it->Sub) { W32PostMessage(w, w->Handle, WM_COMMAND, it->Id, 0); return; }
        /* below the item, on the screen */
        POINT o = W32ScreenOrigin(w);
        LONG sx = o.x + r[i].left, sy = o.y;
        BarOpen = (int)i;
        w->Top->MenuWaiting = TRUE;
        W32DrawMenuBar(w);
        w->Top->MenuWaiting = FALSE;
        W32SendMessage(w, WM_ENTERMENULOOP, FALSE, 0, TRUE);
        HWND h = w->Handle;
        W32TrackPopupMenu(it->Sub, 0, sx, sy, w, FALSE);
        if (!W32WndNoErr(h)) return;
        BarOpen = -1;
        W32SendMessage(w, WM_EXITMENULOOP, FALSE, 0, TRUE);
        W32DrawMenuBar(w);
        return;
    }
}

/* Alt+letter (0: the first menu, F10) */
VOID W32MenuKey(PW32_WND w, WCHAR Ch)
{
    PW32_MENU m = M(w->Menu);
    if (!m || !w->Top) return;
    RECT r[64];
    ULONG n = BarLayout(w, r, 64);
    if (Ch >= L'a' && Ch <= L'z') Ch -= 32;
    for (ULONG i = 0; i < n; i++)
        if (!Ch || Mnemonic(m->Items[i].Text) == Ch) { W32MenuBarClick(w, r[i].left + 1, 1); return; }
}

BOOL WINAPI user32_GetMenuItemRect(HWND h, HMENU hm, UINT Item, LPRECT out)
{
    PW32_WND w = W32Wnd(h);
    if (!w || !out || w->Menu != hm) return FALSE;
    RECT r[64];
    ULONG n = BarLayout(w, r, 64);
    if (Item >= n) return FALSE;
    POINT o = W32ScreenOrigin(w);
    LONG bh = W32MenuBarHeight(w);
    *out = (RECT){ o.x + r[Item].left, o.y - bh, o.x + r[Item].right, o.y };
    return TRUE;
}
int WINAPI user32_MenuItemFromPoint(HWND h, HMENU hm, POINT p) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(hm); UNREFERENCED_PARAMETER(p); return -1; }
BOOL WINAPI user32_GetMenuBarInfo(HWND h, LONG o, LONG i, PVOID mbi) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(mbi); return FALSE; }

/* ------------------------------------------------------------ accelerators */
typedef struct { BYTE fVirt; WORD key, cmd; } ACCEL;
typedef struct { ULONG Count; ACCEL Entries[1]; } W32_ACCEL;
#define FVIRTKEY 1
#define FSHIFT 4
#define FCONTROL 8
#define FALT 0x10

static HACCEL MakeAccel(const ACCEL *e, ULONG n)
{
    W32_ACCEL *a = ExAllocatePoolZero(NonPagedPool, sizeof(W32_ACCEL) + n * sizeof(ACCEL), 'cA23');
    if (!a) return NULL;
    a->Count = n;
    memcpy(a->Entries, e, n * sizeof(ACCEL));
    return (HACCEL)a;
}
static W32_ACCEL *Acc(HACCEL h)
{
    /* accelerator tables are pool memory: check it looks like one */
    if (!h || (ULONG_PTR)h < MM_USER_LIMIT) return NULL;
    W32_ACCEL *a = (W32_ACCEL *)h;
    return a->Count < 4096 ? a : NULL;
}
HACCEL WINAPI user32_CreateAcceleratorTableW(const ACCEL *e, int n) { return n > 0 && e ? MakeAccel(e, n) : NULL; }
HACCEL WINAPI user32_CreateAcceleratorTableA(const ACCEL *e, int n) { return user32_CreateAcceleratorTableW(e, n); }
BOOL WINAPI user32_DestroyAcceleratorTable(HACCEL h) { W32_ACCEL *a = Acc(h); if (!a) return FALSE; ExFreePool(a); return TRUE; }
int WINAPI user32_CopyAcceleratorTableW(HACCEL h, ACCEL *out, int n)
{
    W32_ACCEL *a = Acc(h);
    if (!a) return 0;
    if (!out) return a->Count;
    int k = MIN(n, (int)a->Count);
    memcpy(out, a->Entries, k * sizeof(ACCEL));
    return k;
}
int WINAPI user32_CopyAcceleratorTableA(HACCEL h, ACCEL *out, int n) { return user32_CopyAcceleratorTableW(h, out, n); }
HACCEL WINAPI user32_LoadAcceleratorsW(HINSTANCE Inst, LPCWSTR Name)
{
    PW32_MODULE m = W32ModuleFromHandle(Inst);
    ULONG size;
    const UCHAR *p = m ? W32ResourceFind(m, Name, MAKEINTRESOURCEW(9), 0, &size) : NULL;
    if (!p) return NULL;
    /* 8-byte entries; the last has 0x80 in its flags */
    ACCEL e[256];
    ULONG n = 0;
    for (ULONG off = 0; off + 8 <= size && n < 256; off += 8) {
        WORD f = *(const WORD *)(p + off);
        e[n].fVirt = (BYTE)(f & 0x7F);
        e[n].key = *(const WORD *)(p + off + 2);
        e[n].cmd = *(const WORD *)(p + off + 4);
        n++;
        if (f & 0x80) break;
    }
    return MakeAccel(e, n);
}
HACCEL WINAPI user32_LoadAcceleratorsA(HINSTANCE Inst, LPCSTR Name)
{
    if ((ULONG_PTR)Name < 0x10000) return user32_LoadAcceleratorsW(Inst, (LPCWSTR)Name);
    WCHAR w[128];
    W32AtoW(w, 128, Name, -1);
    return user32_LoadAcceleratorsW(Inst, w);
}

BOOL W32TranslateAccelerator(PW32_WND w, HACCEL h, LPMSG m, BOOLEAN Unicode)
{
    W32_ACCEL *a = Acc(h);
    if (!a || !w || !m) return FALSE;
    BOOLEAN key = m->message == WM_KEYDOWN || m->message == WM_SYSKEYDOWN;
    BOOLEAN chr = m->message == WM_CHAR || m->message == WM_SYSCHAR;
    if (!key && !chr) return FALSE;
    BOOLEAN shift = (W32KeyState[VK_SHIFT] & 0x80) != 0, ctrl = (W32KeyState[VK_CONTROL] & 0x80) != 0, alt = (W32KeyState[VK_MENU] & 0x80) != 0;
    for (ULONG i = 0; i < a->Count; i++) {
        ACCEL *e = &a->Entries[i];
        if (e->fVirt & FVIRTKEY) {
            if (!key || e->key != (WORD)m->wParam) continue;
            if (!!(e->fVirt & FSHIFT) != shift || !!(e->fVirt & FCONTROL) != ctrl || !!(e->fVirt & FALT) != alt) continue;
        } else {
            if (!chr) continue;
            WCHAR c = Unicode ? (WCHAR)m->wParam : (WCHAR)(UCHAR)m->wParam;
            if (c != e->key) continue;
            if (!!(e->fVirt & FALT) != alt) continue;
        }
        PW32_WND top = W32TopOf(w);
        if (top && (top->Style & WS_DISABLED)) return FALSE;
        if (top && top->Menu) W32SendMessage(w, WM_INITMENU, (WPARAM)top->Menu, 0, TRUE);
        /* a disabled menu item stops its accelerator */
        if (top && top->Menu) {
            W32_MITEM *it = Find(M(top->Menu), e->cmd, 0, NULL, NULL);
            if (it && (it->State & MFS_DISABLED_ALL)) return TRUE;
        }
        W32SendMessage(w, WM_COMMAND, MAKEWPARAM(e->cmd, 1), 0, TRUE);
        return TRUE;
    }
    return FALSE;
}
int WINAPI user32_TranslateAcceleratorW(HWND h, HACCEL a, LPMSG m) { return W32TranslateAccelerator(W32WndNoErr(h), a, m, TRUE); }
int WINAPI user32_TranslateAcceleratorA(HWND h, HACCEL a, LPMSG m) { return W32TranslateAccelerator(W32WndNoErr(h), a, m, FALSE); }

VOID W32MenuInitialize(VOID) { ExInitializeFastMutex(&MenuLock); }
