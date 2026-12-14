// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <gst/gst.h>
#include <time.h>

// Linux can slew CLOCK_MONOTONIC while the DVB presentation clock and
// 48 kHz PCM continue at the hardware rate. Use one origin for both tracks.
static inline GstClockTime playback_clock(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return GST_TIMESPEC_TO_TIME(ts);
}

static inline int decoder_lag_ms(GstClockTime elapsed, guint64 pts90k) {
    if (!pts90k)
        return -1;
    GstClockTime pts = gst_util_uint64_scale(pts90k, GST_SECOND, 90000);
    if (pts > elapsed)
        return -1;
    return (elapsed - pts) / GST_MSECOND;
}
