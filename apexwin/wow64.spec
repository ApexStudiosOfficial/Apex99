# wow64.spec - what W32WOW.DLL (the Win32 subsystem built for x86, running 32-bit Windows
# programs on 64-bit ApexOS) imports from the 64-bit kernel, and how each call is converted.
# tools/mkwow.py turns this into build64/gen/wowthunks.c and the import library.
#
#   ret name(args)          a function; ret and each argument is one of
#       v   nothing (return only)
#       i   a 32-bit value (integers, enums, BOOLEAN, CHAR...)
#       p   a pointer, or SIZE_T (zero-extended)
#       q   a 64-bit value (ULONGLONG: two slots)
#       L   a LARGE_INTEGER by value (two slots)
#       r   a RECT by value (four slots); as the return type: the caller's hidden pointer
#       W   a PSHWINDOW (the window's 64-bit copy is made and kept in step)
#       S   a PSURFACE (its 64-bit description is made for the call; the pixels are shared)
#       I   a PAPXIMAGE (its 64-bit description, kept)
#       T   a PKTHREAD (what 32-bit code sees of a thread <-> the real one)
#   custom name             hand-written in apexwin/wow64.c (WowC_name)
#   data name               a variable: the 32-bit side reads it in place (same layout)

# ------------------------------------------------------------ data
data KeSseEnabled
data MmStatistics
data ShColors
data ShComputerName
data ShUserName
data ShMouseX
data ShMouseY

# ------------------------------------------------------------ sound
i PrnAddPage(i, p, i, i, i, i)
i PrnCount()
i PrnDefault()
v PrnEndJob(i, i)
i PrnFind(p)
i PrnGetInfo(i, p)
i PrnStartJob(i, p, p)
i JoyCount()
i JoyGetInfo(i, p)
i JoyGetState(i, p)
i JoyGetXInput(i, p)
i SpkDefaultRate()
i SpkDefaultVoice()
i SpkNewOwner()
v SpkPause(i, i)
v SpkPurge(i)
i SpkRender(i, i, p, p, i, p)
i SpkSpeak(i, i, i, i, p)
i SpkSpeakEx(i, i, i, i, i, p)
i SpkState(i)
i SpkVoiceCount()
i SpkVoiceInfo(i, p)
v AudStreamClose(i)
i AudStreamOpen(i, i)
i AudStreamOutputRate()
i AudStreamQueued(i)
v AudStreamSetVolume(i, i)
i AudStreamWrite(i, p, i, i, i)

# ------------------------------------------------------------ executive, kernel
custom WowDebugString
v ExAcquireFastMutex(p)
p ExAllocatePoolWithTag(i, p, i)
p ExAllocatePoolZero(i, p, i)
v ExFreePoolWithTag(p, i)
v ExInitializeFastMutex(p)
v ExReleaseFastMutex(p)
i HalQueryRealTimeClock(p)
i KeCancelTimer(p)
v KeClearEvent(p)
i KeGetCurrentIrql()
T KeGetCurrentThread()
i KeHasBootOption(p)
v KeInitializeEvent(p, i, i)
v KeInitializeSemaphore(p, i, i)
v KeInitializeTimerEx(p, i)
q KeQueryInterruptTimeNs()
v KeQuerySystemTime(p)
q KeQueryTickCount()
i KeReadStateEvent(p)
i KeReleaseSemaphore(p, i, i, i)
i KeSetEvent(p, i, i)
i KeSetPriorityThread(T, i)
custom KeSetThreadTeb
i KeSetTimerEx(p, L, i, p)
v KeSleepMs(i)
custom KeWaitForMultipleObjects
i KeWaitForSingleObject(p, i, i, i, p)
v KeYieldExecution()
custom PsCreateSystemThread
custom PsTerminateSystemThread
p MiAllocatePages(i)
v MiFreePages(p, i)
p MmAttachSpace(p)
p MmCreateSpace()
v MmDeleteSpace(p)
i MmMapUserPage(i, p)
p MmUnmapUserPage(i)
p MmUserPageAddress(i)
i RtlAnsiToUnicode(p, i, p)
i RtlTimeFieldsToTime(p, p)
v RtlTimeToTimeFields(p, p)

# ------------------------------------------------------------ files and devices
custom IoGetDeviceObjectPointer
i IoQueryDriveKind(i)
i IoReadWholeFile(p, p, p)
custom IoSyncDeviceControl
i IoWriteWholeFile(p, p, i)
i ZwClose(p)
custom ZwCreateFile
i ZwDeleteFile(p)
i ZwFlushBuffersFile(p)
custom ZwOpenFile
i ZwQueryDirectoryFile(p, p, i, i, i, p)
custom ZwQueryInformationFile
custom ZwQueryVolumeInformationFile
i ZwReadFile(p, p, i, p, p)
custom ZwSetInformationFile
i ZwWriteFile(p, p, i, p, p)

# ------------------------------------------------------------ network
v NetQueryConfig(p)
i NetResolve(p, p, i)
v NetTcpClose(p)
custom NetTcpConnect
i NetTcpReadable(p)
i NetTcpRecv(p, p, i, p, i)
i NetTcpSend(p, p, i, i)

# ------------------------------------------------------------ drawing
i FontDraw(S, p, i, i, p, i)
i FontMeasure(p, p)
custom GdiCreateSurface
v GdiDrawImageScaled(S, I, r, i)
v GdiFillRect(S, r, i)
custom GdiFreeSurface
v GdiRoundRect(S, r, i, i, i)
v GdiSetClip(S, p)
i IntersectRect(p, p, p)
v UnionRect(p, p)
p WebFont(i, i, i, i)

# ------------------------------------------------------------ the shell
v BrowserOpenUrl(p)
v ShBringToFront(W)
r ShClientRect(W)
v ShClosePopupMenu()
v ShCloseWindow(W)
custom ShDecodePictureData
i ShDeleteTree(p)
v ShErrorBox(W, p, p)
custom ShFileDialogEx
v ShFilesChanged()
custom ShFreePicture
p ShGetClipboardText(p)
custom ShInputBox
custom ShPrintDialog
v ShInvalidate(r)
v ShInvalidateTaskbar()
v ShInvalidateWindow(W)
i ShIsActive(W)
i ShLaunch(p)
custom ShMessageBox
v ShNotify(p, p)
v ShOpenPath(W, p)
v ShOpenWindow(W)
v ShPlaySound(i)
i ShPopupMenuOpen()
v ShRegisterWindow(W)
i ShRunProgramArgs(p, p, p)
i ShRunProgramFile(p, p, i)
v ShSetClipboardText(p, i)
v ShSetFullScreen(W, i)
custom ShShowPopupMenu
i ShUtf16ToUtf8(p, i, p, i)
v ShWakeDesktop()
custom ShWindowAtPoint
i ShWindowBlocked(W)

# ------------------------------------------------------------ 64-bit Windows programs (a 32-bit program starts one)
custom WowStartNative
