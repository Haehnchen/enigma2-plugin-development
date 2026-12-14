// SPDX-License-Identifier: GPL-3.0-or-later
// OpenATV 8 libusb uses 64-bit timeval fields even on ARMv7. Match its
// timeout ABI when cross-compiling with the Debian armhf toolchain.
#define _FILE_OFFSET_BITS 64
#define _TIME_BITS 64
#include "gamepad.h"
#include <Limelight.h>
#include <errno.h>
#include <fcntl.h>
#include <glib.h>
#include <glob.h>
#include <libusb.h>
#include <linux/input.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>

typedef struct {
    uint16_t buttons;
    uint8_t lt, rt;
    int16_t lx, ly, rx, ry;
} PadState;

static libusb_context *usb;
static libusb_device_handle *device;
static int fd = -1;
static bool announced, grabbed, dropped;
static gint64 rescan;
static PadState pad;
static struct input_absinfo axes[ABS_CNT];

// Queue USB reads ahead of time so forwarding a report never skips a poll.
typedef struct {
    struct libusb_transfer *transfer;
    unsigned char bytes[32];
    bool pending;
} UsbRead;
static UsbRead reads[4];
static bool usb_failed, usb_local;

// Defer short releases so a 60 Hz game sees taps between frames.
enum { MIN_TAP_US = 20000 };
static uint16_t physical, forwarded;
static gint64 release_after[16], next_release;

// The callback sets motor speeds. Only the polling thread touches the device.
static gint motors;
static guint applied;
static gint64 pulse_end;
static unsigned char rumble_endpoint;
static bool ev_rumble;
static int effect_id = -1;
static struct libusb_transfer *output;
static unsigned char packet[8];

void gamepad_rumble(unsigned short index, unsigned short low, unsigned short high) {
    if (index == 0)
        g_atomic_int_set(&motors, ((guint)low << 16) | high);
}

static void LIBUSB_CALL output_done(struct libusb_transfer *transfer) {
    if (transfer->status != LIBUSB_TRANSFER_COMPLETED || transfer->actual_length != sizeof(packet))
        fprintf(stderr, "USB vibration failed\n");
    libusb_free_transfer(transfer);
    output = NULL;
}

static void drive_motors(guint value) {
    if (output || value == applied)
        return;

    applied = value;
    if (device && rumble_endpoint) {
        // Wired Xbox 360 output report. Leave the input transfers queued.
        packet[1] = 8;
        packet[3] = value >> 24;
        packet[4] = value >> 8;

        output = libusb_alloc_transfer(0);
        if (!output)
            return;
        libusb_fill_interrupt_transfer(output, device, rumble_endpoint, packet,
                                       sizeof(packet), output_done, NULL, 100);
        if (libusb_submit_transfer(output)) {
            libusb_free_transfer(output);
            output = NULL;
            fprintf(stderr, "USB vibration failed\n");
        }
    } else if (fd >= 0 && ev_rumble) {
        if (value) {
            struct ff_effect effect = {
                .type = FF_RUMBLE, .id = effect_id, .replay.length = 30000,
                .u.rumble = {.strong_magnitude = value >> 16, .weak_magnitude = value},
            };
            if (ioctl(fd, EVIOCSFF, &effect) < 0)
                return;
            effect_id = effect.id;
        }

        if (effect_id >= 0) {
            struct input_event event = {.type = EV_FF, .code = effect_id, .value = !!value};
            if (write(fd, &event, sizeof(event)) < 0)
                ev_rumble = false;
        }
    }
}

void gamepad_pulse(void) {
    if (announced && (rumble_endpoint || ev_rumble)) {
        gamepad_rumble(0, 32000, 24000);
        pulse_end = g_get_monotonic_time() + 250000;
    }
}

static bool mouse;
static uint16_t mouse_buttons, held;
static gint64 last_move;
static double motion[4];

static void mouse_keys(uint16_t buttons) {
    static const struct { uint16_t flag; int click, key; } bindings[] = {
        {A_FLAG, BUTTON_LEFT, 0}, {B_FLAG, BUTTON_RIGHT, 0}, {X_FLAG, BUTTON_MIDDLE, 0},
        {LEFT_FLAG, 0, 0x25}, {UP_FLAG, 0, 0x26}, {RIGHT_FLAG, 0, 0x27},
        {DOWN_FLAG, 0, 0x28}, {PLAY_FLAG, 0, 0x0d}, {BACK_FLAG, 0, 0x1b},
    };

    for (unsigned i = 0; i < G_N_ELEMENTS(bindings); ++i) {
        if (!((buttons ^ mouse_buttons) & bindings[i].flag))
            continue;
        bool down = buttons & bindings[i].flag;
        if (bindings[i].click)
            LiSendMouseButtonEvent(down ? BUTTON_ACTION_PRESS : BUTTON_ACTION_RELEASE, bindings[i].click);
        else
            LiSendKeyboardEvent(bindings[i].key, down ? KEY_ACTION_DOWN : KEY_ACTION_UP, 0);
    }
    mouse_buttons = buttons;
}

static int axis_delta(int axis, int value, double distance) {
    int magnitude = ABS(value) - 5200;
    if (magnitude <= 0) {
        motion[axis] = 0;
        return 0;
    }

    double v = magnitude / 27568.0;
    double speed = v * v;
    // Soften small pointer movements without changing full speed or scrolling.
    if (axis < 2)
        speed *= 0.4 + 0.6 * v;

    motion[axis] += (value < 0 ? -1 : 1) * speed * distance;
    int delta = motion[axis];
    motion[axis] -= delta;
    return delta;
}

// A held stick may produce no new reports. Cap the step after a stall.
static void move_mouse(gint64 now) {
    if (now - last_move < 8000)
        return;

    double seconds = MIN(now - last_move, 32000) / 1000000.0;
    last_move = now;

    double distance = seconds * (900 + pad.rt * 5) / (1 + pad.lt / 60.0);
    int dx = axis_delta(0, pad.lx, distance);
    int dy = axis_delta(1, -(int)pad.ly, distance);
    int horizontal = axis_delta(2, pad.rx, seconds * 12);
    int vertical = axis_delta(3, pad.ry, seconds * 12);

    if (dx || dy)
        LiSendMouseMoveEvent(dx, dy);
    if (vertical)
        LiSendScrollEvent(vertical);
    if (horizontal)
        LiSendHScrollEvent(horizontal);
}

static void reset_input(void) {
    mouse_keys(0);
    // Ignore buttons held across a mode change until they are released.
    held = pad.buttons;
    physical = forwarded = 0;
    next_release = 0;

    memset(motion, 0, sizeof(motion));
    last_move = g_get_monotonic_time();

    gamepad_rumble(0, 0, 0);
    pulse_end = 0;
}

bool gamepad_toggle_mouse(void) {
    if (announced)
        LiSendMultiControllerEvent(0, 1, 0, 0, 0, 0, 0, 0, 0);
    reset_input();
    mouse = !mouse;
    return mouse;
}

static uint16_t le16(const uint8_t *p) {
    return p[0] | (p[1] << 8);
}

static bool xinput_report(PadState *state, const uint8_t *report, int size) {
    if (size != 20 || report[0] != 0 || report[1] != 20)
        return false;

    // Wired Xbox 360 reports match GameStream's layout. Bit 11 is reserved.
    *state = (PadState){
        .buttons = le16(report + 2) & 0xf7ff,
        .lt = report[4], .rt = report[5],
        .lx = le16(report + 6), .ly = le16(report + 8),
        .rx = le16(report + 10), .ry = le16(report + 12),
    };
    return true;
}

static unsigned char find_rumble_endpoint(void) {
    struct libusb_config_descriptor *cfg;
    if (libusb_get_active_config_descriptor(libusb_get_device(device), &cfg))
        return 0;

    unsigned char endpoint = 0;
    if (cfg->bNumInterfaces && cfg->interface[0].num_altsetting) {
        const struct libusb_interface_descriptor *iface = cfg->interface[0].altsetting;
        for (int i = 0; i < iface->bNumEndpoints; ++i) {
            const struct libusb_endpoint_descriptor *ep = &iface->endpoint[i];
            if (!(ep->bEndpointAddress & LIBUSB_ENDPOINT_IN) &&
                (ep->bmAttributes & LIBUSB_TRANSFER_TYPE_MASK) == LIBUSB_TRANSFER_TYPE_INTERRUPT)
                endpoint = ep->bEndpointAddress;
        }
    }
    libusb_free_config_descriptor(cfg);
    return endpoint;
}

static bool open_usb(void) {
    // Some Solo 4K kernels expose the USB device without an evdev node.
    if (!usb)
        return false;
    device = libusb_open_device_with_vid_pid(usb, 0x045e, 0x028e);
    if (!device)
        return false;

    if (libusb_kernel_driver_active(device, 0) != 0 || libusb_claim_interface(device, 0)) {
        libusb_close(device);
        device = NULL;
        return false;
    }

    rumble_endpoint = find_rumble_endpoint();
    return true;
}

static bool bit(const unsigned char *map, int code) {
    return (map[code / 8] >> (code % 8)) & 1;
}

static bool open_evdev(void) {
    glob_t files = {0};
    glob("/dev/input/event*", 0, NULL, &files);
    for (size_t i = 0; i < files.gl_pathc; ++i) {
        const char *path = files.gl_pathv[i];
        int candidate = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (candidate < 0)
            continue;

        unsigned char keys[(KEY_CNT + 7) / 8] = {0};
        if (ioctl(candidate, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) < 0 ||
            !bit(keys, BTN_SOUTH) || !bit(keys, BTN_EAST) ||
            ioctl(candidate, EVIOCGABS(ABS_X), &axes[ABS_X]) < 0 ||
            ioctl(candidate, EVIOCGABS(ABS_Y), &axes[ABS_Y]) < 0) {
            close(candidate);
            continue;
        }

        unsigned char ff[(FF_CNT + 7) / 8] = {0};
        if (ioctl(candidate, EVIOCGBIT(EV_FF, sizeof(ff)), ff) >= 0 && bit(ff, FF_RUMBLE)) {
            int rw = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if (rw >= 0) {
                close(candidate);
                candidate = rw;
                ev_rumble = true;
            }
        }

        fd = candidate;
        for (int axis = ABS_Z; axis <= ABS_RZ; ++axis) {
            axes[axis] = (struct input_absinfo){0};
            ioctl(fd, EVIOCGABS(axis), &axes[axis]);
        }
        printf("PADNODE %s\n", path);
        break;
    }
    globfree(&files);
    return fd >= 0;
}

static bool discover(void) {
    rescan = g_get_monotonic_time() + G_TIME_SPAN_SECOND;
    return open_usb() || open_evdev();
}

bool gamepad_init(void) {
    if (libusb_init(&usb) < 0)
        usb = NULL;
    return discover();
}

static int scale(int code, int value, int range) {
    struct input_absinfo *a = &axes[code];
    if (a->maximum <= a->minimum)
        return range / 2;

    int64_t n = CLAMP(value, a->minimum, a->maximum) - (int64_t)a->minimum;
    return n * range / ((int64_t)a->maximum - a->minimum);
}

static void button(unsigned flag, bool down) {
    if (down)
        pad.buttons |= flag;
    else
        pad.buttons &= ~flag;
}

static void event(int type, int code, int value) {
    static const uint16_t flags[KEY_CNT] = {
        [BTN_SOUTH] = A_FLAG, [BTN_EAST] = B_FLAG, [BTN_WEST] = X_FLAG,
        [BTN_NORTH] = Y_FLAG, [BTN_TL] = LB_FLAG, [BTN_TR] = RB_FLAG,
        [BTN_SELECT] = BACK_FLAG, [BTN_START] = PLAY_FLAG, [BTN_MODE] = SPECIAL_FLAG,
        [BTN_THUMBL] = LS_CLK_FLAG, [BTN_THUMBR] = RS_CLK_FLAG,
        [BTN_DPAD_UP] = UP_FLAG, [BTN_DPAD_DOWN] = DOWN_FLAG,
        [BTN_DPAD_LEFT] = LEFT_FLAG, [BTN_DPAD_RIGHT] = RIGHT_FLAG,
    };

    if (type == EV_KEY && code < KEY_CNT) {
        button(flags[code], value);
        if (code == BTN_TL2 && !axes[ABS_Z].maximum)
            pad.lt = value ? 255 : 0;
        if (code == BTN_TR2 && !axes[ABS_RZ].maximum)
            pad.rt = value ? 255 : 0;
    } else if (type == EV_ABS) {
        switch (code) {
        case ABS_X: pad.lx = scale(code, value, 65535) - 32768; break;
        case ABS_Y: pad.ly = 32767 - scale(code, value, 65535); break;
        case ABS_RX: pad.rx = scale(code, value, 65535) - 32768; break;
        case ABS_RY: pad.ry = 32767 - scale(code, value, 65535); break;
        case ABS_Z: pad.lt = scale(code, value, 255); break;
        case ABS_RZ: pad.rt = scale(code, value, 255); break;
        case ABS_HAT0X:
            button(LEFT_FLAG, value < 0);
            button(RIGHT_FLAG, value > 0);
            break;
        case ABS_HAT0Y:
            button(UP_FLAG, value < 0);
            button(DOWN_FLAG, value > 0);
            break;
        }
    }
}

static void send_buttons(uint16_t buttons) {
    LiSendMultiControllerEvent(0, 1, buttons, pad.lt, pad.rt, pad.lx, pad.ly, pad.rx, pad.ry);
}

static void forward_state(gint64 now) {
    held &= pad.buttons;
    uint16_t input = pad.buttons & ~held;
    if (mouse) {
        mouse_keys(input);
        return;
    }

    // A second press supersedes a pending release. Send both transitions.
    uint16_t pressed = input & ~physical;
    if (pressed & forwarded)
        send_buttons(forwarded & ~pressed);

    uint16_t buttons = input;
    next_release = 0;
    for (unsigned i = 0; i < G_N_ELEMENTS(release_after); ++i) {
        uint16_t bit = 1u << i;
        if (pressed & bit)
            release_after[i] = now + MIN_TAP_US;
        if (!(buttons & bit) && (forwarded & bit) && now < release_after[i]) {
            buttons |= bit;
            if (!next_release || release_after[i] < next_release)
                next_release = release_after[i];
        }
    }

    physical = input;
    forwarded = buttons;
    send_buttons(buttons);
}

static void report(bool local) {
    if (local)
        printf("STATE %04x %d %d %d %d %d %d\n", pad.buttons, pad.lt, pad.rt,
               pad.lx, pad.ly, pad.rx, pad.ry);
    else
        forward_state(g_get_monotonic_time());
}

static void LIBUSB_CALL usb_report(struct libusb_transfer *transfer) {
    UsbRead *read = transfer->user_data;
    read->pending = false;
    if (usb_failed || transfer->status != LIBUSB_TRANSFER_COMPLETED) {
        usb_failed = true;
        return;
    }

    bool valid = xinput_report(&pad, transfer->buffer, transfer->actual_length);
    read->pending = libusb_submit_transfer(transfer) == 0;
    if (!read->pending)
        usb_failed = true;
    if (valid)
        report(usb_local);
}

static void start_reads(bool local) {
    usb_local = local;
    usb_failed = false;
    for (unsigned i = 0; i < G_N_ELEMENTS(reads); ++i) {
        UsbRead *read = &reads[i];
        read->transfer = libusb_alloc_transfer(0);
        if (!read->transfer) {
            usb_failed = true;
            break;
        }

        libusb_fill_interrupt_transfer(read->transfer, device, 0x81, read->bytes,
                                       sizeof(read->bytes), usb_report, read, 0);
        read->pending = libusb_submit_transfer(read->transfer) == 0;
        if (!read->pending) {
            usb_failed = true;
            break;
        }
    }
}

static void stop_reads(void) {
    usb_failed = true;
    for (unsigned i = 0; i < G_N_ELEMENTS(reads); ++i)
        if (reads[i].pending)
            libusb_cancel_transfer(reads[i].transfer);

    // A cancelled transfer still belongs to libusb until its callback runs.
    for (unsigned i = 0; i < G_N_ELEMENTS(reads); ++i) {
        while (reads[i].pending)
            libusb_handle_events(usb);
        libusb_free_transfer(reads[i].transfer);
        reads[i].transfer = NULL;
    }
}

static void disconnect(bool local) {
    if (announced && !local)
        LiSendMultiControllerEvent(0, 0, 0, 0, 0, 0, 0, 0, 0);
    pad = (PadState){0};
    reset_input();

    if (device) {
        stop_reads();
        while (output)
            libusb_handle_events(usb);
        drive_motors(0);
        while (output)
            libusb_handle_events(usb);
        rumble_endpoint = 0;
        libusb_release_interface(device, 0);
        libusb_close(device);
        device = NULL;
    }

    if (fd >= 0) {
        drive_motors(0);
        if (effect_id >= 0)
            ioctl(fd, EVIOCRMFF, effect_id);
        effect_id = -1;
        ev_rumble = false;
        close(fd);
        fd = -1;
    }

    announced = grabbed = dropped = false;
    puts("PAD OFF");
}

static void sync_evdev(void) {
    unsigned char keys[(KEY_CNT + 7) / 8] = {0};
    if (ioctl(fd, EVIOCGKEY(sizeof(keys)), keys) >= 0)
        for (int key = BTN_GAMEPAD; key <= BTN_DPAD_RIGHT; ++key)
            if (bit(keys, key))
                event(EV_KEY, key, 1);

    for (int code = ABS_X; code <= ABS_HAT0Y; ++code) {
        struct input_absinfo info;
        if (ioctl(fd, EVIOCGABS(code), &info) == 0)
            event(EV_ABS, code, info.value);
    }
}

static void poll_evdev(bool local, gint64 wait) {
    struct pollfd p = {.fd = fd, .events = POLLIN};
    if (poll(&p, 1, (wait + 999) / 1000) <= 0)
        return;

    struct input_event events[32];
    ssize_t n = read(fd, events, sizeof(events));
    if (n <= 0) {
        if (!n || (errno != EAGAIN && errno != EINTR))
            disconnect(local);
        return;
    }

    for (size_t i = 0; i < n / sizeof(*events); ++i) {
        struct input_event *e = &events[i];
        if (e->type == EV_SYN && e->code == SYN_DROPPED)
            dropped = true;
        if (e->type == EV_SYN && e->code == SYN_REPORT) {
            // After an overrun, rebuild the state at the next report boundary.
            if (dropped) {
                pad = (PadState){0};
                sync_evdev();
                dropped = false;
            }
            report(local);
        } else if (!dropped)
            event(e->type, e->code, e->value);
    }
}

void gamepad_poll(bool local) {
    if (!device && fd < 0) {
        if (g_get_monotonic_time() >= rescan)
            discover();
        g_usleep(20000);
        return;
    }

    if (fd >= 0 && !grabbed) {
        if (ioctl(fd, EVIOCGRAB, 1) < 0) {
            if (errno != EBUSY)
                disconnect(local);
            g_usleep(20000);
            return;
        }
        grabbed = true;
        sync_evdev();
    }

    if (!announced) {
        bool rumble = rumble_endpoint || ev_rumble;
        if (!local) {
            uint16_t capabilities = LI_CCAP_ANALOG_TRIGGERS | (rumble ? LI_CCAP_RUMBLE : 0);
            LiSendControllerArrivalEvent(0, 1, LI_CTYPE_XBOX, 0xf7ff, capabilities);
        }

        puts(device ? "PAD USB" : "PAD EVDEV");
        if (local && rumble)
            puts("RUMBLE");

        announced = true;
        report(local);
        if (device)
            start_reads(local);
    }

    gint64 now = g_get_monotonic_time();
    if (pulse_end && now >= pulse_end) {
        pulse_end = 0;
        gamepad_rumble(0, 0, 0);
    }
    drive_motors(mouse ? 0 : (guint)g_atomic_int_get(&motors));

    if (mouse)
        move_mouse(now);
    if (next_release && next_release <= now)
        forward_state(now);

    gint64 wait = next_release ? MIN(next_release - now, 16000) : 16000;
    if (mouse)
        wait = MIN(wait, 8000);

    if (device) {
        struct timeval timeout = {.tv_usec = wait};
        int rc = usb_failed ? 0 : libusb_handle_events_timeout(usb, &timeout);
        if (usb_failed || (rc && rc != LIBUSB_ERROR_INTERRUPTED))
            disconnect(local);
    } else {
        poll_evdev(local, wait);
    }
}

void gamepad_close(bool local) {
    if (device || fd >= 0)
        disconnect(local);
    if (usb) {
        libusb_exit(usb);
        usb = NULL;
    }
}
