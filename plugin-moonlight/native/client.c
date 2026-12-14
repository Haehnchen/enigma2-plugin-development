// SPDX-License-Identifier: GPL-3.0-or-later
// Enigma2 handles the remote and releases the DVB decoders during playback.
#include <arpa/inet.h>
#include <gst/app/gstappsrc.h>
#include <signal.h>
#include <sys/stat.h>
#include <openssl/rand.h>
#include "client.h"
#include "errors.h"
#include "audio.h"
#include "gamepad.h"
#include "controls.h"
#include "playback.h"
#ifdef __arm__
#include <fcntl.h>
#include <linux/dvb/video.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

static int fps = 60;
static int height = 720;
static int bitrate = 5000;
static gboolean controller;
static gboolean prefer_hevc;

static GstElement *pipeline;
static GstAppSrc *source;
static GstBus *bus;
static GstClockTime origin;
#ifdef __arm__
static int video_fd = -1;
#endif

static volatile sig_atomic_t stopping;
static gint disconnected;
static gint received;
static gint frames, video_bytes, host_tenths, host_samples;

// Sample outside the receive thread. Decoder time is the DVB presentation
// clock, not the end-to-end delay from an input event to the TV.
static void statistics(gint64 elapsed) {
    uint32_t rtt, variance;
    int ping = LiGetEstimatedRttInfo(&rtt, &variance) ? (int)rtt : -1;
    int count = g_atomic_int_exchange(&frames, 0);
    int bytes = g_atomic_int_exchange(&video_bytes, 0);
    int total = g_atomic_int_exchange(&host_tenths, 0);
    int samples = g_atomic_int_exchange(&host_samples, 0);

    int lag = -1;
#ifdef __arm__
    // Read the original 90 kHz ticks. The sink rounds each tick to
    // 11111 ns, which would add another 36 ms per hour to the display.
    if (video_fd < 0 && g_atomic_int_get(&received))
        video_fd = open("/dev/dvb/adapter0/video0", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    guint64 pts = 0;
    if (video_fd >= 0 && ioctl(video_fd, VIDEO_GET_PTS, &pts) == 0)
        lag = decoder_lag_ms(playback_clock() - origin, pts);
#endif

    printf("STATS %d %d %d %d %d\n", (int)((count * G_TIME_SPAN_SECOND + elapsed / 2) / elapsed),
           (int)(bytes * 8000LL / elapsed), ping, samples ? total / samples : -1, lag);
}

static void stop(int sig) {
    stopping = 1;
}

static void terminated(int error) {
    if (error)
        fprintf(stderr, "Moonlight connection ended (%d)\n", error);
    g_atomic_int_set(&disconnected, error ? -1 : 1);
}

// Use the negotiated format when the host falls back from HEVC to H.264.
static int setup(int format, int width, int height, int rate, void *ctx, int flags) {
    gboolean hevc = format == VIDEO_FORMAT_H265;
    if (!hevc && format != VIDEO_FORMAT_H264)
        return -1;

    GError *error = NULL;
    const char *video = "appsrc name=frames is-live=true format=time ! ";
    const char *audio =
        " appsrc name=audio is-live=true format=time "
        "caps=audio/x-raw,format=S16LE,layout=interleaved,rate=48000,channels=2 ! ";
#ifdef __arm__
    const char *video_out = "dvbvideosink sync=false async=false";
    const char *audio_out = "dvbaudiosink sync=false async=false";
#else
    // Docker has X11 but no DVB devices. Keep the software decoder out of the IPK.
    const char *video_out = hevc
        ? "avdec_h265 max-threads=2 ! videoconvert ! ximagesink sync=false handle-events=false"
        : "avdec_h264 max-threads=2 ! videoconvert ! ximagesink sync=false handle-events=false";
    const char *audio_out = "fakesink sync=false async=false";
#endif

    gchar *description = g_strconcat(video, hevc ? "h265parse" : "h264parse",
                                    " config-interval=-1 ! ", video_out, audio, audio_out, NULL);
    pipeline = gst_parse_launch(description, &error);
    g_free(description);
    if (error) {
        fprintf(stderr, "Video pipeline: %s\n", error->message);
        g_error_free(error);
        return 1;
    }

    source = GST_APP_SRC(gst_bin_get_by_name(GST_BIN(pipeline), "frames"));
    GstCaps *caps = gst_caps_new_simple(hevc ? "video/x-h265" : "video/x-h264",
        "stream-format", G_TYPE_STRING, "byte-stream", "alignment", G_TYPE_STRING, "au",
        "framerate", GST_TYPE_FRACTION, fps, 1, NULL);
    gst_app_src_set_caps(source, caps);
    gst_caps_unref(caps);

    bus = gst_element_get_bus(pipeline);
    if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        return -1;

    origin = playback_clock();
    audio_start(pipeline, origin);
    printf("CODEC %s\n", hevc ? "H.265" : "H.264");
    return 0;
}

// Moonlight submits one complete Annex B access unit, sometimes in several chunks.
static int submit(PDECODE_UNIT unit) {
    g_atomic_int_inc(&frames);
    g_atomic_int_add(&video_bytes, unit->fullLength);
    if (unit->frameHostProcessingLatency) {
        g_atomic_int_add(&host_tenths, unit->frameHostProcessingLatency);
        g_atomic_int_inc(&host_samples);
    }

    // Request a keyframe on overflow to avoid dropping individual reference frames.
    if (gst_app_src_get_current_level_buffers(source) >= 3 ||
        gst_app_src_get_current_level_bytes(source) > 1024 * 1024)
        return DR_NEED_IDR;

    GstBuffer *buffer = gst_buffer_new_allocate(NULL, unit->fullLength, NULL);
    gsize offset = 0;
    for (PLENTRY p = unit->bufferList; p; p = p->next)
        offset += gst_buffer_fill(buffer, offset, p->data, p->length);

    GST_BUFFER_PTS(buffer) = playback_clock() - origin;
    GST_BUFFER_DURATION(buffer) = GST_SECOND / fps;
    if (gst_app_src_push_buffer(source, buffer) != GST_FLOW_OK)
        return DR_NEED_IDR;

    if (g_atomic_int_compare_and_exchange(&received, 0, 1))
        puts("VIDEO");
    return DR_OK;
}

static int video_error(void) {
    GstMessage *msg = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    if (!msg)
        return 0;

    GError *error = NULL;
    gst_message_parse_error(msg, &error, NULL);
    fprintf(stderr, "Video error: %s\n", error->message);
    g_error_free(error);
    gst_message_unref(msg);
    return 1;
}

static int pair_server(SERVER_DATA *server) {
    if (server->paired)
        return 0;

    unsigned short random;
    if (RAND_bytes((unsigned char *)&random, sizeof(random)) != 1)
        return 1;

    char pin[5];
    snprintf(pin, sizeof(pin), "%04u", random % 10000u);
    printf("PIN %s\n", pin);
    if (gs_pair(server, pin) != GS_OK) {
        fprintf(stderr, "Sunshine pairing failed\n");
        return 1;
    }
    return 0;
}

static int apps(SERVER_DATA *server) {
    PAPP_LIST list = NULL;
    if (gs_applist(server, &list) != GS_OK) {
        fprintf(stderr, "Cannot read Sunshine app list\n");
        return 1;
    }

    printf("RUNNING %d\n", server->currentGame);
    for (PAPP_LIST app = list; app; app = app->next) {
        if (app->id <= 0 || !app->name || !*app->name)
            continue;

        // Keep multiline titles on one protocol line.
        gchar *title = g_base64_encode((const guchar *)app->name, strlen(app->name));
        printf("APP %d %s\n", app->id, title);
        g_free(title);
    }
    return 0;
}

static gboolean can_decode_hevc(void) {
    GstElementFactory *parser = gst_element_factory_find("h265parse");
    if (!parser)
        return FALSE;
    gst_object_unref(parser);
#ifdef __arm__
    GstElementFactory *decoder = gst_element_factory_find("dvbvideosink");
#else
    GstElementFactory *decoder = gst_element_factory_find("avdec_h265");
#endif
    if (!decoder)
        return FALSE;

    GstCaps *caps = gst_caps_from_string("video/x-h265,stream-format=byte-stream,alignment=au");
    gboolean supported = gst_element_factory_can_sink_any_caps(decoder, caps);
    gst_caps_unref(caps);
    gst_object_unref(decoder);
    return supported;
}

static int connect_stream(SERVER_DATA *server, int id) {
    if (server->currentGame && server->currentGame != id) {
        fprintf(stderr, "The active app changed. Reload the app list.\n");
        return 1;
    }

    STREAM_CONFIGURATION cfg;
    LiInitializeStreamConfiguration(&cfg);
    cfg.width = height == 720 ? 1280 : 1920;
    cfg.height = height;
    cfg.fps = fps;
    cfg.bitrate = bitrate;
    cfg.packetSize = 1392;
    cfg.streamingRemotely = STREAM_CFG_AUTO;
    cfg.audioConfiguration = AUDIO_CONFIGURATION_STEREO;

    cfg.supportedVideoFormats = VIDEO_FORMAT_H264;
    if (prefer_hevc && (server->serverInfo.serverCodecModeSupport & SCM_HEVC) && can_decode_hevc())
        cfg.supportedVideoFormats |= VIDEO_FORMAT_H265;
    cfg.encryptionFlags = ENCFLG_ALL;

    int mask = controller && gamepad_init() ? 1 : 0;
    if (gs_start_app(server, &cfg, id, false, true, mask) != GS_OK) {
        fprintf(stderr, "Sunshine could not start the app\n");
        return 1;
    }

    CONNECTION_LISTENER_CALLBACKS listener = {
        .connectionTerminated = terminated,
        .rumble = gamepad_rumble,
    };
    DECODER_RENDERER_CALLBACKS decoder = {
        .setup = setup,
        .submitDecodeUnit = submit,
        .capabilities = CAPABILITY_DIRECT_SUBMIT,
    };

    if (LiStartConnection(&server->serverInfo, &cfg, &listener, &decoder,
                          &moonlight_audio, NULL, 0, NULL, 0)) {
        fprintf(stderr, "Moonlight stream connection failed\n");
        return 1;
    }
    return 0;
}

static int poll_stream(void) {
    // Wait for the first frame so Sunshine handles the refresh as a separate IDR.
    gint64 sampled = g_get_monotonic_time();
    gint64 refresh = 0;
    gboolean requested = FALSE;

    while (!stopping && !g_atomic_int_get(&disconnected)) {
        if (!requested && g_atomic_int_get(&received)) {
            if (!refresh)
                refresh = g_get_monotonic_time() + 80000;
            if (g_get_monotonic_time() >= refresh) {
                requested = TRUE;
                LiRequestIdrFrame();
            }
        }

        controls_poll(false, controller);

        gint64 now = g_get_monotonic_time();
        if (now - sampled >= G_TIME_SPAN_SECOND) {
            statistics(now - sampled);
            sampled = now;
        }
        if (video_error())
            return 1;

        if (controller)
            gamepad_poll(false);
        else
            g_usleep(20000);
    }
    return g_atomic_int_get(&disconnected) < 0;
}

static int stream(SERVER_DATA *server, int id) {
    gboolean connected = connect_stream(server, id) == 0;
    int result = connected ? poll_stream() : 1;

    if (controller)
        gamepad_close(false);
#ifdef __arm__
    if (video_fd >= 0)
        close(video_fd);
#endif
    if (connected)
        LiStopConnection();
    return result;
}

static void stop_video(void) {
    if (pipeline) {
        audio_stop();
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_clear_object(&source);
        gst_clear_object(&bus);
        gst_object_unref(pipeline);
    }
}

static int monitor_gamepad(void) {
    if (!gamepad_init())
        puts("PAD OFF");

    while (!stopping) {
        controls_poll(true, true);
        gamepad_poll(true);
    }

    gamepad_close(true);
    return 0;
}

#ifndef __arm__
#include "../tests/testcard.h"
#endif

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    umask(0077);

    bool monitor = argc == 2 && !strcmp(argv[1], "gamepad");
    bool play = argc == 10 && !strcmp(argv[1], "stream");
    bool pair = argc == 4 && !strcmp(argv[1], "pair");
    bool list = argc == 4 && !strcmp(argv[1], "apps");
    bool quit = argc == 5 && !strcmp(argv[1], "quit");

    if (monitor || play) {
        controls_init();
        signal(SIGINT, stop);
        signal(SIGTERM, stop);
    }
    if (monitor)
        return monitor_gamepad();

    int id = 0;
    if (play || quit) {
        char *end;
        long value = strtol(argv[4], &end, 10);
        if (value <= 0 || value > G_MAXINT || *end)
            return 2;
        id = value;
    }

    if (play) {
        height = atoi(argv[5]);
        fps = atoi(argv[6]);
        bitrate = atoi(argv[7]);
        controller = !strcmp(argv[8], "1");
        prefer_hevc = !strcmp(argv[9], "h265");
        if ((height != 720 && height != 1080) || (fps != 30 && fps != 60) ||
            bitrate < 1000 || bitrate > 40000 || (!prefer_hevc && strcmp(argv[9], "h264")))
            return 2;
    }

    struct in_addr ip;
    if ((!play && !pair && !list && !quit) || inet_pton(AF_INET, argv[2], &ip) != 1) {
        fprintf(stderr, "Usage: moonlight gamepad | pair IPv4 KEYDIR | apps IPv4 KEYDIR | "
                        "quit IPv4 KEYDIR ID | stream IPv4 KEYDIR ID HEIGHT FPS KBPS GAMEPAD h264|h265\n");
        return 2;
    }
#ifndef __arm__
    const char *card = g_getenv("MOONLIGHT_TEST_CARD");
    if (play && card)
        return test_card(card);
#endif

    SERVER_DATA server = {0};
    if (gs_init(&server, argv[2], 0, argv[3], 0, true) != GS_OK) {
        fprintf(stderr, "Cannot reach Sunshine at %s\n", argv[2]);
        return 1;
    }

    if (pair)
        return pair_server(&server);
    if (!server.paired) {
        fprintf(stderr, "Pair with Sunshine first\n");
        return 1;
    }
    if (list)
        return apps(&server);
    if (quit) {
        if (server.currentGame != id || gs_quit_app(&server) != GS_OK) {
            fprintf(stderr, "Could not quit the active app. Reload the app list.\n");
            return 1;
        }
        return 0;
    }

    gst_init(NULL, NULL);
    int result = stream(&server, id);
    stop_video();
    return result;
}
