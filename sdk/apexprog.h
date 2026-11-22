/*
 * apexprog.h - the header for Apex programs (programs that are installed
 * separately, like Apex Office, rather than built into ApexOS).
 *
 * A program is a PE file that imports what it uses from "apexos.dll" - the
 * shell, GDI, fonts, files and the rest, as declared in the ApexOS headers.
 * Build it with the Makefile's PROGRAM rule; it starts in
 *
 *     NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
 *
 * which ApexOS calls on the desktop thread every time the program is
 * started (Args->FirstRun says whether it was just loaded). Register the
 * windows on the first run, then open one.
 *
 * The kernel's variables (Apxw, ShColors, ShIcons...) are reached through
 * their import slots; the build makes that invisible by force-including the
 * generated apexdata.h.
 */
#pragma once
#include "../apexwin/shell.h"
#include "../apexwin/http.h"

PAPXFONT WebFont(UCHAR Family, BOOLEAN Bold, BOOLEAN Italic, LONG Size);   /* the browser's fonts */
enum { APEX_FONT_SANS, APEX_FONT_SERIF, APEX_FONT_MONO };

double sqrt(double); double sin(double); double cos(double); double tan(double); double atan(double);
double atan2(double, double); double floor(double); double ceil(double); double fabs(double);
double pow(double, double); double log(double); double exp(double); double fmod(double, double);
double round(double); double trunc(double);

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args);
