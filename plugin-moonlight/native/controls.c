// SPDX-License-Identifier: GPL-3.0-or-later
#include "controls.h"
#include "gamepad.h"
#include <Limelight.h>
#include <fcntl.h>
#include <glib.h>
#include <stdio.h>
#include <unistd.h>

// Enigma2 owns stdin. Never put keyboard text in arguments, files or logs.
static bool enabled;
static char line[2048];
static size_t used;

void controls_init(void) {
    int flags = fcntl(STDIN_FILENO, F_GETFL);
    enabled = flags >= 0 && !fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK);
}

static void command(bool local, bool controller) {
    if (local) {
        if (!strcmp(line, "VIBRATE"))
            gamepad_pulse();
        return;
    }

    if (!strcmp(line, "MOUSE") && controller) {
        printf("MOUSE %d\n", gamepad_toggle_mouse());
    } else if (!strcmp(line, "ENTER")) {
        LiSendKeyboardEvent(0x0d, KEY_ACTION_DOWN, 0);
        LiSendKeyboardEvent(0x0d, KEY_ACTION_UP, 0);
    } else if (g_str_has_prefix(line, "TEXT ")) {
        gsize length;
        guchar *text = g_base64_decode(line + 5, &length);
        if (length && length <= 1024 && g_utf8_validate((char *)text, length, NULL))
            LiSendUtf8TextEvent((char *)text, length);
        g_free(text);
    }
}

void controls_poll(bool local, bool controller) {
    if (!enabled)
        return;

    char data[2048];
    ssize_t count = read(STDIN_FILENO, data, sizeof(data));
    if (count == 0)
        enabled = false;

    for (ssize_t i = 0; i < count; ++i) {
        if (data[i] == '\n') {
            if (used < sizeof(line)) {
                line[used] = 0;
                command(local, controller);
            }
            memset(line, 0, sizeof(line));
            used = 0;
        } else if (used < sizeof(line)) {
            line[used++] = data[i];
        }
    }
}
