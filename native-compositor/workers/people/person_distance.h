#pragma once

#include <stddef.h>

enum { PERSON_DISTANCE_QUADRANTS = 4 };

typedef struct {
    /* NAN means the detector found no usable person in that view. */
    double closest_m;
    double quadrant_m[PERSON_DISTANCE_QUADRANTS];
} PersonDistances;

/* Boxes are normalized [left, top, right, bottom, score] coordinates. */
void person_distance_estimate(const double boxes[][5], size_t count,
                              unsigned frame_width, unsigned frame_height,
                              double scale_pixel_meters, PersonDistances *result);
