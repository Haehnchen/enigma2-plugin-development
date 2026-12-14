// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio.h"
#include "playback.h"
#include <opus/opus_multistream.h>

enum { RATE = 48000, CHANNELS = 2, CHUNK = RATE / 200, MAX_FRAME = RATE / 50 };
static OpusMSDecoder *decoder;
static int samples;

static GMutex lock;
static GByteArray *pending;
static GstAppSrc *source;
static GThread *clock_thread;
static GstClockTime origin;
static gint done;

static int init(int config, POPUS_MULTISTREAM_CONFIGURATION format, void *ctx, int flags) {
    if (format->channelCount != CHANNELS || format->sampleRate != RATE ||
        format->samplesPerFrame <= 0 || format->samplesPerFrame > MAX_FRAME)
        return -1;

    samples = format->samplesPerFrame;
    decoder = opus_multistream_decoder_create(RATE, CHANNELS, format->streams,
        format->coupledStreams, format->mapping, NULL);
    return decoder ? 0 : -1;
}

static void decode(char *packet, int length) {
    opus_int16 pcm[MAX_FRAME * CHANNELS];
    // NULL is a lost packet. Opus reconstructs the missing samples.
    int n = opus_multistream_decode(decoder, (unsigned char *)packet, length, pcm, samples, 0);
    if (n <= 0)
        return;

    g_mutex_lock(&lock);
    g_byte_array_append(pending, (guint8 *)pcm, n * CHANNELS * sizeof(*pcm));
    const guint limit = MAX_FRAME * CHANNELS * sizeof(*pcm);
    if (pending->len > limit)
        g_byte_array_remove_range(pending, 0, pending->len - limit);
    g_mutex_unlock(&lock);
}

static void cleanup(void) {
    opus_multistream_decoder_destroy(decoder);
    decoder = NULL;
}

AUDIO_RENDERER_CALLBACKS moonlight_audio = {
    .init = init,
    .decodeAndPlaySample = decode,
    .cleanup = cleanup,
};

static gpointer pump(gpointer data) {
    GstClockTime next = playback_clock();
    while (!g_atomic_int_get(&done)) {
        // Silence keeps the DVB clock running between Opus packets.
        opus_int16 pcm[CHUNK * CHANNELS] = {0};

        g_mutex_lock(&lock);
        guint bytes = MIN(pending->len, sizeof(pcm));
        if (bytes) {
            memcpy(pcm, pending->data, bytes);
            g_byte_array_remove_range(pending, 0, bytes);
        }
        g_mutex_unlock(&lock);

        if (gst_app_src_get_current_level_bytes(source) < 4 * sizeof(pcm)) {
            GstBuffer *buffer = gst_buffer_new_memdup(pcm, sizeof(pcm));
            // Compensate for dvbaudiosink buffering on the Solo 4K.
            GST_BUFFER_PTS(buffer) = next - origin + 35 * GST_MSECOND;
            GST_BUFFER_DURATION(buffer) = 5 * GST_MSECOND;
            if (gst_app_src_push_buffer(source, buffer) != GST_FLOW_OK)
                break;
        }

        next += 5 * GST_MSECOND;
        GstClockTime now = playback_clock();
        if (next > now)
            g_usleep((next - now) / GST_USECOND);
        else if (now - next > 20 * GST_MSECOND)
            next = now;
    }
    return NULL;
}

void audio_start(GstElement *pipeline, GstClockTime start) {
    origin = start;
    source = GST_APP_SRC(gst_bin_get_by_name(GST_BIN(pipeline), "audio"));
    pending = g_byte_array_new();
    clock_thread = g_thread_new("audio-clock", pump, NULL);
}

void audio_stop(void) {
    if (!clock_thread)
        return;

    g_atomic_int_set(&done, 1);
    g_thread_join(clock_thread);
    gst_object_unref(source);
    g_byte_array_unref(pending);
}
