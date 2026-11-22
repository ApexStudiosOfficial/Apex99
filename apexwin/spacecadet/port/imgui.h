/*
 * imgui.h - ApexOS doesn't use Dear ImGui: the game's menus and dialogs are
 * ApexOS menus and message boxes (see pinball.c). Only the few type names the
 * game's headers mention are defined here.
 */
#pragma once
typedef unsigned int ImU32;
typedef unsigned short ImWchar;
struct ImVec2 { float x, y; ImVec2() : x(0), y(0) {} ImVec2(float a, float b) : x(a), y(b) {} };
struct ImVec4 { float x, y, z, w; ImVec4() : x(0), y(0), z(0), w(0) {} ImVec4(float a, float b, float c, float d) : x(a), y(b), z(c), w(d) {} };
template <typename T> struct ImVector { int Size = 0; T *Data = nullptr; };
struct ImGuiIO;
struct ImGuiContext;
struct ImGuiSettingsHandler;
struct ImGuiTextBuffer;
#define IM_COL32(R, G, B, A) (((ImU32)(A) << 24) | ((ImU32)(B) << 16) | ((ImU32)(G) << 8) | ((ImU32)(R)))
#define IM_ARRAYSIZE(a) ((int)(sizeof(a) / sizeof(*(a))))
