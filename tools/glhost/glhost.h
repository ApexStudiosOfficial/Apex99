/* glhost.h - what Apex GL needs from the kernel, for building it on Linux (tests) */
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>
#include <math.h>
typedef void VOID; typedef void *PVOID; typedef int LONG; typedef unsigned int ULONG; typedef unsigned char UCHAR, BOOLEAN;
typedef char CHAR; typedef short SHORT; typedef unsigned short USHORT; typedef const char *PCSTR; typedef unsigned long ULONG_PTR;
typedef size_t SIZE_T;
#define TRUE 1
#define FALSE 0
#define MAX(a,b) ((a)>(b)?(a):(b))
#define MIN(a,b) ((a)<(b)?(a):(b))
#define CLAMP(x,a,b) ((x)<(a)?(a):(x)>(b)?(b):(x))
#define ARRAYSIZE(a) (sizeof(a)/sizeof((a)[0]))
#define NonPagedPool 0
#define ExAllocatePoolWithTag(t,n,g) malloc(n)
#define ExAllocatePoolZero(t,n,g) calloc(1,n)
#define ExFreePool free
#define DbgPrint printf
typedef struct { PVOID GlContext; } KTHREAD;
extern KTHREAD HostThread;
#define KeGetCurrentThread() (&HostThread)
static inline void ApexWinGetSize(int h, int *w, int *hh) { (void)h; *w = 640; *hh = 480; }
static inline void ApexWinPresent(int h, const uint32_t *p, int w, int hh, int pitch) { (void)h;(void)p;(void)w;(void)hh;(void)pitch; }
