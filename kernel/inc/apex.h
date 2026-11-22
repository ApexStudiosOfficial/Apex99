/*
 * apex.h - the one header kernel components include (like ntoskrnl's ntos.h)
 */
#ifndef _APEX_H_
#define _APEX_H_

#include "apexdef.h"
#include "arch.h"
#include "ke.h"
#include "mm.h"
#include "ex.h"
#include "io.h"
#include "net.h"
#include "ldr.h"
#include "px.h"

#ifdef __x86_64__
#define APEX_ARCH_NAME      "x86-64"
#define APEX_BITS           64
#else
#define APEX_ARCH_NAME      "x86"
#define APEX_BITS           32
#endif
#define APEX_VERSION_MAJOR  0
#define APEX_VERSION_MINOR  APEX_MILESTONE
#ifndef APEX_MILESTONE
#define APEX_MILESTONE      14
#endif
#define APEX_STR2(x)        #x
#define APEX_STR(x)         APEX_STR2(x)
#define APEX_MILESTONE_STR  APEX_STR(APEX_MILESTONE)

#endif
