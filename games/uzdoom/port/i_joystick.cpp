/*
** i_joystick.cpp - UZDoom on ApexOS: no game controllers yet.
**
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#include "basics.h"
#include "m_joy.h"
#include "tarray.h"
#include "d_eventbase.h"

void I_StartupJoysticks() {}
void I_ShutdownInput() {}
void I_GetJoysticks(TArray<IJoystickConfig *> &sticks) { sticks.Clear(); }
void I_GetAxes(float axes[NUM_AXIS_CODES]) { for (int i = 0; i < NUM_AXIS_CODES; i++) axes[i] = 0; }
void I_Rumble(double high_freq, double low_freq, double left_trig, double right_trig) {}
void I_ProcessJoysticks() {}
IJoystickConfig *I_UpdateDeviceList() { return nullptr; }
