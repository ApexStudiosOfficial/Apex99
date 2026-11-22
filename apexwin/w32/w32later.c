/* temporary: filled in by comctl32, advapi32 and winmm */
#include "w32.h"

/* MDI frames: their default handling is the ordinary one here */
LRESULT WINAPI user32_DefWindowProcA(HWND, UINT, WPARAM, LPARAM);
LRESULT WINAPI user32_DefWindowProcW(HWND, UINT, WPARAM, LPARAM);
LRESULT WINAPI user32_DefFrameProcA(HWND h, HWND c, UINT m, WPARAM w, LPARAM l) { UNREFERENCED_PARAMETER(c); return user32_DefWindowProcA(h, m, w, l); }
LRESULT WINAPI user32_DefFrameProcW(HWND h, HWND c, UINT m, WPARAM w, LPARAM l) { UNREFERENCED_PARAMETER(c); return user32_DefWindowProcW(h, m, w, l); }
LRESULT WINAPI user32_DefMDIChildProcA(HWND h, UINT m, WPARAM w, LPARAM l) { return user32_DefWindowProcA(h, m, w, l); }
LRESULT WINAPI user32_DefMDIChildProcW(HWND h, UINT m, WPARAM w, LPARAM l) { return user32_DefWindowProcW(h, m, w, l); }
BOOL WINAPI user32_TranslateMDISysAccel(HWND h, LPMSG m) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(m); return FALSE; }

/* security descriptors: ApexOS has one user per program and no ACLs to speak of */
BOOL WINAPI advapi32_GetKernelObjectSecurity(HANDLE h, DWORD i, PVOID sd, DWORD n, LPDWORD need) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(sd); if (need) *need = 20; if (n < 20) { W32SetLastError(122); return FALSE; } memset(sd, 0, 20); *(PUCHAR)sd = 1; return TRUE; }
BOOL WINAPI advapi32_SetKernelObjectSecurity(HANDLE h, DWORD i, PVOID sd) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(sd); return TRUE; }
BOOL WINAPI advapi32_GetSecurityDescriptorDacl(PVOID sd, LPBOOL present, PVOID *acl, LPBOOL def) { UNREFERENCED_PARAMETER(sd); if (present) *present = FALSE; if (acl) *acl = NULL; if (def) *def = FALSE; return TRUE; }
BOOL WINAPI advapi32_GetSecurityDescriptorSacl(PVOID sd, LPBOOL present, PVOID *acl, LPBOOL def) { return advapi32_GetSecurityDescriptorDacl(sd, present, acl, def); }
BOOL WINAPI advapi32_GetSecurityDescriptorOwner(PVOID sd, PVOID *o, LPBOOL def) { UNREFERENCED_PARAMETER(sd); if (o) *o = NULL; if (def) *def = FALSE; return TRUE; }
BOOL WINAPI advapi32_GetSecurityDescriptorGroup(PVOID sd, PVOID *o, LPBOOL def) { return advapi32_GetSecurityDescriptorOwner(sd, o, def); }
BOOL WINAPI advapi32_GetSecurityDescriptorControl(PVOID sd, PWORD c, LPDWORD rev) { UNREFERENCED_PARAMETER(sd); if (c) *c = 0; if (rev) *rev = 1; return TRUE; }
DWORD WINAPI advapi32_GetSecurityDescriptorLength(PVOID sd) { UNREFERENCED_PARAMETER(sd); return 20; }
BOOL WINAPI advapi32_IsValidSecurityDescriptor(PVOID sd) { return sd != NULL; }
BOOL WINAPI advapi32_IsValidAcl(PVOID a) { return a != NULL; }

BOOL WINAPI kernel32_SetVolumeLabelA(LPCSTR r, LPCSTR l) { UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(l); W32SetLastError(5); return FALSE; }

/* ole32 odds and ends */
HRESULT WINAPI ole32_CoDisconnectObject(PVOID u, DWORD r) { UNREFERENCED_PARAMETER(u); UNREFERENCED_PARAMETER(r); return 0; }
HRESULT WINAPI ole32_OleLockRunning(PVOID u, BOOL l, BOOL c) { UNREFERENCED_PARAMETER(u); UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(c); return 0; }
HRESULT WINAPI ole32_OleRun(PVOID u) { UNREFERENCED_PARAMETER(u); return 0; }
HRESULT WINAPI ole32_ProgIDFromCLSID(const VOID *c, LPWSTR *p) { UNREFERENCED_PARAMETER(c); if (p) *p = NULL; return 0x800401F3; /* CO_E_CLASSSTRING */ }
