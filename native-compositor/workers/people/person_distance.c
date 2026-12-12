#include "person_distance.h"

#include <math.h>

void person_distance_estimate(const double boxes[][5], size_t count,
                              unsigned frame_width, unsigned frame_height,
                              double scale_pixel_meters, PersonDistances *result) {
    if (!result) return;
    result->closest_m = NAN;
    for (int quadrant = 0; quadrant < PERSON_DISTANCE_QUADRANTS; ++quadrant)
        result->quadrant_m[quadrant] = NAN;

    if (!boxes || !count || !frame_width || !frame_height ||
        !isfinite(scale_pixel_meters) || scale_pixel_meters <= 0.0)
        return;

    for (size_t index = 0; index < count; ++index) {
        const double *box = boxes[index];
        if (!isfinite(box[0]) || !isfinite(box[1]) || !isfinite(box[2]) ||
            !isfinite(box[3]) || !isfinite(box[4]) ||
            box[0] < 0.0 || box[0] > 1.0 || box[1] < 0.0 || box[1] > 1.0 ||
            box[2] < 0.0 || box[2] > 1.0 || box[3] < 0.0 || box[3] > 1.0 ||
            box[4] < 0.0 || box[4] > 1.0 || box[2] <= box[0] || box[3] <= box[1])
            continue;

        const double height_pixels = (box[3] - box[1]) * frame_height;
        if (!isfinite(height_pixels) || height_pixels <= 0.0) continue;
        const double distance = scale_pixel_meters / height_pixels;
        if (!isfinite(distance) || distance <= 0.0) continue;

        const int quadrant = (box[1] + box[3] >= 1.0 ? 2 : 0) +
                             (box[0] + box[2] >= 1.0 ? 1 : 0);
        if (!isfinite(result->closest_m) || distance < result->closest_m)
            result->closest_m = distance;
        if (!isfinite(result->quadrant_m[quadrant]) || distance < result->quadrant_m[quadrant])
            result->quadrant_m[quadrant] = distance;
    }
}
