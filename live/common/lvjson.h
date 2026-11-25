/*
 * lvjson.h - a little JSON for the Apex Live programs (Sam Assistant's conversations and the
 * Claude API, SceneCraft's scripts): parsing into a tree, escaping strings, and base64.
 */
#pragma once
#include "ofc.h"

typedef struct JVAL JVAL;
enum { J_NULL, J_FALSE, J_TRUE, J_NUM, J_STR, J_ARR, J_OBJ };
struct JVAL { UCHAR Type; PCHAR Str; LONG Num; ULONG Count; JVAL **Items; PCHAR *Keys; };
JVAL   *JsonParse(PCSTR Text, ULONG Len);   /* free with JsonFree */
VOID    JsonFree(JVAL *v);
JVAL   *JsonGet(JVAL *Obj, PCSTR Key);
PCSTR   JsonStr(JVAL *v);                   /* "" unless a string */
VOID    JsonEscape(OFC_BUF *B, PCSTR Text);
PCSTR   JsonNextObject(PCSTR Text, PCSTR End, PCSTR *ObjEnd);   /* the next complete {...} at the top level */
VOID    Base64Encode(OFC_BUF *B, const UCHAR *Data, ULONG Len);
ULONG   Base64Decode(PCSTR In, PUCHAR Out, ULONG Max);
