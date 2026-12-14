// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdbool.h>

bool gamepad_init(void);
void gamepad_poll(bool local);
void gamepad_close(bool local);
bool gamepad_toggle_mouse(void);
void gamepad_rumble(unsigned short index, unsigned short low, unsigned short high);
void gamepad_pulse(void);
