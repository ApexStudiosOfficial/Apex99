/*
 * scenecraft.h - SceneCraft (SCENE.EXE, Apex Live): a screenwriting program, ported from the
 * WPF version. A script is a list of beats - dialogue (a character and a line) and scenes (action
 * and description) - written on the left, laid out as a screenplay on the right, reordered and
 * edited in place, saved as .scene files (the same JSON as the Windows version's) and exported as
 * screenplay-style text. 79 skins (skins.c), the Apex Guard ones with their character's picture.
 */
#pragma once
#include "lv.h"
#include "lvjson.h"

typedef struct { UCHAR N; ULONG C[8]; USHORT O[8]; } SC_GRAD;
enum { SG_WINDOW, SG_MENU, SG_HEADER, SG_TITLEBOX, SG_PILL, SG_PANEL, SG_PANELIN, SG_PRIMARY, SG_SECONDARY, SG_DIALOGUE, SG_SCENE, SG_LOGO, SG_TEXTBOX, SG_COUNT };
enum {
    K_MENUFG, K_MENUBORDER, K_HGLOSSTOP, K_HGLOSSBOT, K_HBORDER, K_TITLETOP, K_TITLEBOT, K_TITLEFG, K_PILLBORDER, K_PILLFG,
    K_PANELTOP, K_PANELBOT, K_STRIPE, K_SCRIPTBG, K_LABEL, K_DARK, K_MID, K_HINT, K_PRIFG, K_PRITOP, K_PRIBOT, K_SECFG, K_SECTOP,
    K_SECBOT, K_CARDTOP, K_CARDBOT, K_CGLOSSTOP, K_CGLOSSBOT, K_CHARNAME, K_DIALOGUE, K_SCENETEXT, K_SCENELABEL, K_SHADOW,
    K_LOGOTOP, K_LOGOBOT, K_LOGOFG, K_TBOUTER, K_TBINNER, K_TBFG, K_EMPTYICON, K_EMPTYTITLE, K_EMPTYSUB, K_SCANLINE, K_RAY,
    K_GLOW, K_PATTERN, K_COUNT
};
enum { F_GLOSS = 1, F_RIM = 2, F_STRIPE = 4, F_SCRIPTBG = 8, F_SCANLINE = 16, F_RAYS = 32, F_PATTERN = 64, F_LEATHER = 128, F_GRID = 256, F_FIRE = 512 };
enum { R_PANEL, R_CARD, R_BTN, R_TEXTBOX, R_TITLE, R_PILL };
typedef struct {
    PCSTR Name;
    UCHAR HeaderH;
    CHAR Symbol;                            /* ScSymbolNames, or -1 */
    UCHAR Radius[6];
    SC_GRAD G[SG_COUNT];
    ULONG K[K_COUNT];
    USHORT Flags;
    UCHAR CardBorder10;                     /* the cards' border, tenths of a pixel */
} SC_SKIN;
extern const SC_SKIN ScSkins[];
extern const ULONG ScSkinCount;
extern const PCSTR ScSymbolNames[];
