// SPDX-License-Identifier: GPL-3.0-or-later
#include <assert.h>
#include <math.h>
#include "../native/audio.c"

// Check each channel after Opus decoding, before the audio clock drains the queue.
static void test_stereo(int channel) {
    OPUS_MULTISTREAM_CONFIGURATION format = {
        .sampleRate = RATE, .channelCount = 2, .streams = 1, .coupledStreams = 1,
        .samplesPerFrame = MAX_FRAME, .mapping = {0, 1},
    };
    assert(init(AUDIO_CONFIGURATION_STEREO, &format, NULL, 0) == 0);
    pending = g_byte_array_new();

    OpusEncoder *encoder = opus_encoder_create(RATE, 2, OPUS_APPLICATION_RESTRICTED_LOWDELAY, NULL);
    assert(encoder);
    opus_int16 pcm[MAX_FRAME * 2] = {0};
    for (int i = 0; i < MAX_FRAME; i++)
        pcm[2 * i + channel] = 1800 * sin(2 * G_PI * 500 * i / RATE);

    unsigned char packet[1500];
    int bytes = opus_encode(encoder, pcm, MAX_FRAME, packet, sizeof(packet));
    assert(bytes > 0);

    decode((char *)packet, bytes);
    assert(pending->len == sizeof(pcm));

    const opus_int16 *out = (const opus_int16 *)pending->data;
    int level[2] = {0};
    for (int i = 0; i < MAX_FRAME * 2; i++)
        level[i % 2] += abs(out[i]);
    assert(level[channel] > 4 * level[1 - channel]);

    opus_encoder_destroy(encoder);
    g_byte_array_unref(pending);
    cleanup();
}

int main(void) {
    test_stereo(0);
    test_stereo(1);

    struct timespec before, after;
    assert(clock_gettime(CLOCK_MONOTONIC_RAW, &before) == 0);
    GstClockTime start = playback_clock();
    assert(clock_gettime(CLOCK_MONOTONIC_RAW, &after) == 0);
    assert(start >= GST_TIMESPEC_TO_TIME(before) && start <= GST_TIMESPEC_TO_TIME(after));

    assert(decoder_lag_ms(GST_SECOND, 0) == -1);
    assert(decoder_lag_ms(GST_SECOND, 90001) == -1);
    assert(decoder_lag_ms(GST_SECOND, 90000) == 0);

    // Check the 90 kHz conversion over a long stream. An integer nanosecond
    // approximation per tick would introduce 36 ms of error every hour.
    for (guint64 seconds = 1; seconds <= 12 * 3600; seconds++) {
        GstClockTime now = seconds * GST_SECOND + 38 * GST_MSECOND;
        assert(decoder_lag_ms(now, seconds * 90000) == 38);
    }
    assert(decoder_lag_ms(5 * GST_SECOND, 438300) == 130);
    return 0;
}
