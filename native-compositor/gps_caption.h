#pragma once
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    bool valid;
    double lat, lon, report_time, received;
} GpsCaptionFix;

bool gps_caption_parse(const char *line, double wall_now, double mono_now, GpsCaptionFix *fix);
void gps_caption_format(const GpsCaptionFix *fix, bool enabled, double wall_now,
                        double mono_now, char *out, size_t size);
void gps_caption_start(bool mqtt_enabled);
void gps_caption_text(char *out, size_t size);
