// SPDX-License-Identifier: GPL-3.0-or-later
// Exercise both input paths without a controller, Enigma2 or a live PC.
#include <assert.h>
#include "../native/gamepad.c"
#include "../native/controls.c"

static int arrivals, reports, mask;
static PadState sent, previous;
static int submitted, cancelled;
static const uint8_t sample[20] = {
    0, 20, 0x11, 0x99, 64, 255, 0, 128, 255, 127, 1, 0, 255, 255
};

int libusb_submit_transfer(struct libusb_transfer *t) {
    assert(t->endpoint == 0x81 && !t->timeout && t->length >= (int)sizeof(sample));
    submitted++;
    return 0;
}

int libusb_handle_events_timeout(libusb_context *ctx, struct timeval *timeout) {
    assert(submitted == G_N_ELEMENTS(reads));
    struct libusb_transfer *t = reads[0].transfer;
    memcpy(t->buffer, sample, sizeof(sample));
    t->actual_length = sizeof(sample);
    t->status = LIBUSB_TRANSFER_COMPLETED;
    t->callback(t);
    return 0;
}

int libusb_cancel_transfer(struct libusb_transfer *t) {
    t->status = LIBUSB_TRANSFER_CANCELLED;
    cancelled++;
    return 0;
}

int libusb_handle_events(libusb_context *ctx) {
    for (unsigned i = 0; i < G_N_ELEMENTS(reads); i++) {
        if (reads[i].pending) {
            assert(reads[i].transfer->status == LIBUSB_TRANSFER_CANCELLED);
            reads[i].transfer->callback(reads[i].transfer);
        }
    }
    return 0;
}

int LiSendControllerArrivalEvent(uint8_t index, uint16_t active, uint8_t type,
                                 uint32_t buttons, uint16_t capabilities) {
    assert(!index && active == 1 && type == LI_CTYPE_XBOX);
    assert((buttons & A_FLAG) && (capabilities & LI_CCAP_ANALOG_TRIGGERS));
    arrivals++;
    return 0;
}

int LiSendMultiControllerEvent(short index, short active, int buttons, unsigned char lt,
                               unsigned char rt, short lx, short ly, short rx, short ry) {
    assert(!index);
    mask = active;
    previous = sent;
    sent = (PadState){buttons, lt, rt, lx, ly, rx, ry};
    reports++;
    return 0;
}

static int clicks, keycode, dx, dy, scrolls, text_received;

int LiSendMouseButtonEvent(char action, int button) {
    assert(button == BUTTON_LEFT);
    clicks += action == BUTTON_ACTION_PRESS ? 1 : -1;
    return 0;
}

int LiSendMouseMoveEvent(short x, short y) {
    dx += x;
    dy += y;
    return 0;
}

int LiSendScrollEvent(signed char value) {
    scrolls += value;
    return 0;
}

int LiSendHScrollEvent(signed char value) {
    return 0;
}

int LiSendKeyboardEvent(short key, char action, char modifiers) {
    keycode = action == KEY_ACTION_DOWN ? key : 0;
    return 0;
}

int LiSendUtf8TextEvent(const char *text, unsigned int length) {
    assert(length == strlen("Städte") && !memcmp(text, "Städte", length));
    text_received++;
    return 0;
}

static void test_mouse(void) {
    pad = (PadState){.buttons = A_FLAG};
    announced = true;
    forward_state(1000);
    assert(gamepad_toggle_mouse() && !sent.buttons);

    int baseline = reports;
    forward_state(2000);
    assert(!clicks);  // Held while changing modes
    pad.buttons = 0;
    forward_state(3000);

    pad = (PadState){.buttons = A_FLAG | LEFT_FLAG, .lx = 300, .ly = -400};
    forward_state(4000);
    move_mouse(last_move + 20000);
    assert(clicks == 1 && keycode == 0x25 && !dx && !dy);

    // An 80 ms nudge at a quarter of the active range should move just two units.
    pad.lx = pad.ly = 12092;
    for (int i = 0; i < 10; ++i)
        move_mouse(last_move + 8000);
    assert(dx == 2 && dy == -2);

    pad.lx = pad.ly = 0;
    pad.ry = 18984;
    for (int i = 0; i < 20; ++i)
        move_mouse(last_move + 20000);
    assert(scrolls == 1);

    dx = dy = 0;
    pad.lx = pad.ly = 32767;
    for (int i = 0; i < 10; ++i)
        move_mouse(last_move + 20000);
    assert(dx == 179 && dy == -179 && reports == baseline);

    assert(!gamepad_toggle_mouse() && !clicks && !keycode);
    pad = (PadState){0};
    forward_state(5000);
    assert(!sent.buttons && !sent.lx && !sent.ly);
}

static void test_text_and_rumble(void) {
    strcpy(line, "TEXT U3TDpGR0ZQ==");
    command(false, true);
    assert(text_received == 1);

    gamepad_rumble(0, 0x1234, 0x5678);
    assert(g_atomic_int_get(&motors) == 0x12345678);
    gamepad_rumble(1, 0, 0);
    assert(g_atomic_int_get(&motors) == 0x12345678);
    disconnect(false);
    assert(!g_atomic_int_get(&motors));
}

static void test_usb(void) {
    assert(!xinput_report(&pad, sample, 19));
    assert(!xinput_report(&pad, (uint8_t[20]){1, 20}, 20));

    device = (libusb_device_handle *)&pad;
    gamepad_poll(false);
    assert(arrivals == 1 && reports == 2 && mask == 1);
    assert(sent.buttons == (A_FLAG | Y_FLAG | UP_FLAG | PLAY_FLAG | LB_FLAG));
    assert(sent.lt == 64 && sent.rt == 255);
    assert(sent.lx == -32768 && sent.ly == 32767 && sent.rx == 1 && sent.ry == -1);
    assert(submitted == G_N_ELEMENTS(reads) + 1);

    stop_reads();
    assert(cancelled == G_N_ELEMENTS(reads) && reports == 2);
    device = NULL;
    disconnect(false);
    assert(!mask && !sent.buttons && !sent.lt && !sent.rt);
}

static void test_short_taps(void) {
    // A pending release must not delay other buttons or axes.
    pad.buttons = A_FLAG;
    forward_state(1000);
    assert(sent.buttons == A_FLAG);
    pad.buttons = B_FLAG;
    pad.rx = 5555;
    forward_state(5000);
    assert(sent.buttons == (A_FLAG | B_FLAG) && sent.rx == 5555);
    assert(next_release == 1000 + MIN_TAP_US);
    forward_state(next_release);
    assert(sent.buttons == B_FLAG && !next_release);
    pad.buttons = 0;
    forward_state(80000);
    assert(!sent.buttons && !next_release);

    pad.buttons = A_FLAG;
    forward_state(81000);
    pad.buttons = 0;
    forward_state(85000);
    pad.buttons = A_FLAG;
    forward_state(89000);
    assert(!previous.buttons && sent.buttons == A_FLAG);
    pad.buttons = 0;
    forward_state(93000);
    disconnect(false);
    assert(!next_release && !forwarded && !physical);
}

static void test_evdev(void) {
    axes[ABS_Y] = (struct input_absinfo){.minimum = -32768, .maximum = 32767};
    axes[ABS_Z] = (struct input_absinfo){.minimum = 0, .maximum = 1023};
    event(EV_ABS, ABS_Y, -32768);
    event(EV_ABS, ABS_Z, 512);
    event(EV_ABS, ABS_HAT0X, -1);
    event(EV_KEY, BTN_SOUTH, 1);
    event(EV_KEY, BTN_EAST, 1);
    event(EV_KEY, BTN_SOUTH, 0);
    report(false);
    assert(sent.buttons == (B_FLAG | LEFT_FLAG) && sent.ly == 32767 && sent.lt == 127);

    event(EV_ABS, ABS_HAT0X, 0);
    event(EV_KEY, BTN_EAST, 0);
    assert(!pad.buttons);
}

int main(void) {
    test_usb();
    test_short_taps();
    test_evdev();
    test_mouse();
    test_text_and_rumble();
    puts("Gamepad tests passed");
}
