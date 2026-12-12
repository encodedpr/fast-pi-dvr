#include "workers/people/person_distance.h"

#include <assert.h>
#include <math.h>

int main(void) {
    PersonDistances result;
    const double boxes[][5] = {
        {0.10, 0.10, 0.20, 0.30, 0.9}, /* front: 216 px, 4.63 m */
        {0.60, 0.10, 0.70, 0.20, 0.9}, /* back: 108 px, 9.26 m */
        {0.10, 0.60, 0.20, 0.85, 0.9}, /* driver: 270 px, 3.70 m */
        {0.60, 0.60, 0.70, 0.80, 0.9}, /* passenger: 216 px, 4.63 m */
        {0.10, 0.10, 0.20, 0.10, 0.9}, /* invalid height */
    };
    person_distance_estimate(boxes, 5, 1920, 1080, 1000, &result);
    assert(fabs(result.closest_m - 1000.0 / 270.0) < 1e-9);
    assert(fabs(result.quadrant_m[0] - 1000.0 / 216.0) < 1e-9);
    assert(fabs(result.quadrant_m[1] - 1000.0 / 108.0) < 1e-9);
    assert(fabs(result.quadrant_m[2] - 1000.0 / 270.0) < 1e-9);
    assert(fabs(result.quadrant_m[3] - 1000.0 / 216.0) < 1e-9);
    person_distance_estimate(NULL, 0, 1920, 1080, 1000, &result);
    assert(isnan(result.closest_m));
    for (int q = 0; q < 4; ++q) assert(isnan(result.quadrant_m[q]));
    person_distance_estimate(boxes, 5, 1920, 1080, 0, &result);
    assert(isnan(result.closest_m));
    return 0;
}
