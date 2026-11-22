/*
 * wowside.h - included first in every file of W32WOW.DLL (the Win32 subsystem built for x86,
 * running 32-bit Windows programs on 64-bit ApexOS; see apexwin/wow64.c).
 *
 * The kernel's variables are read in place through their import slots (the 64-bit kernel keeps
 * them at addresses 32-bit code can reach, with the same layout); Apxw and the fault hooks are
 * the WoW side's own (wowlocal.c), and debug output is formatted here.
 */
#define KeSseEnabled     (*__imp_KeSseEnabled)
#define MmStatistics     (*__imp_MmStatistics)
#define ShColors         (*__imp_ShColors)
#define ShComputerName   (*__imp_ShComputerName)
#define ShUserName       (*__imp_ShUserName)
#define ShMouseX         (*__imp_ShMouseX)
#define ShMouseY         (*__imp_ShMouseY)
#define Apxw             WowApxw
#define KiW32FaultHandler WowFaultHook
#define KiW32ClockHook   WowClockHook
#define DbgPrint         WowDbgPrint
