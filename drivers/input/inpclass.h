/*
 * inpclass.h - interface between input port drivers and kbdclass/mouclass
 */
#ifndef _INPCLASS_H_
#define _INPCLASS_H_
#include "../../kernel/inc/apex.h"

#define KEYBOARD_CLASS_NAME     L"\\Device\\KeyboardClass0"
#define POINTER_CLASS_NAME      L"\\Device\\PointerClass0"

/* private: lets port drivers publish what the mouse can do */
#define IOCTL_INTERNAL_MOUSE_SET_ATTRIBUTES CTL_CODE(FILE_DEVICE_MOUSE, 0x0081, METHOD_NEITHER, FILE_ANY_ACCESS)

/* Port drivers call this to get the class device + service callback. */
NTSTATUS InpConnectToClass(PCWSTR ClassName, PCONNECT_DATA Connect);

#endif
