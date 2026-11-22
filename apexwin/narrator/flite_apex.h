/* flite_apex.h - put in front of every Flite file (-include): what ApexOS's small libc lacks (Milestone 37) */
#ifndef _FLITE_APEX_H
#define _FLITE_APEX_H
#include <stdio.h>
#include <stdlib.h>
#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif
#ifndef RAND_MAX
#define RAND_MAX 0x7FFF
#endif
int rand(void);
#ifndef stdin
#define stdin ((FILE *)0)
#endif
#endif
