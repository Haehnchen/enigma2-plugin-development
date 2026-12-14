// SPDX-License-Identifier: GPL-3.0-or-later
// The generated test card has an AUD before each frame. Pace it like a live host.
static int submit_test_frames(const char *path) {
    gchar *data = NULL;
    gsize length = 0;
    if (!g_file_get_contents(path, &data, &length, NULL) || !length) {
        fprintf(stderr, "Missing H.264 test card\n");
        return 1;
    }
    const char aud[] = {0, 0, 0, 1, 9};
    GstClockTime start = playback_clock();
    gsize pos = 0;
    for (int frame = 0; frame < fps * 12 && !stopping; ++frame) {
        gsize end = pos + 1;
        while (end + sizeof(aud) <= length && memcmp(data + end, aud, sizeof(aud)))
            end++;
        if (end + sizeof(aud) > length)
            end = length;
        LENTRY entry = {.data = data + pos, .length = end - pos};
        DECODE_UNIT unit = {.bufferList = &entry, .fullLength = entry.length};
        if (submit(&unit) != DR_OK || video_error()) {
            g_free(data);
            return 1;
        }
        pos = end == length ? 0 : end;
        GstClockTime next = start + (frame + 1) * GST_SECOND / fps;
        GstClockTime now = playback_clock();
        if (next > now)
            g_usleep((next - now) / GST_USECOND);
    }
    g_free(data);
    return 0;
}

static int test_card(const char *path) {
    gst_init(NULL, NULL);
    int result = setup(VIDEO_FORMAT_H264, 1280, 720, fps, NULL, 0) || submit_test_frames(path);
    stop_video();
    return result;
}
