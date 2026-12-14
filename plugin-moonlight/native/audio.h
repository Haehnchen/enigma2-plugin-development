// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <gst/app/gstappsrc.h>
#include <Limelight.h>

extern AUDIO_RENDERER_CALLBACKS moonlight_audio;
void audio_start(GstElement *pipeline, GstClockTime start);
void audio_stop(void);
