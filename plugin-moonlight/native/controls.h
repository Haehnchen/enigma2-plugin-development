// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdbool.h>

void controls_init(void);
void controls_poll(bool local, bool controller);
