#include "terrain_mapper.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static double mean(const uint8_t *pixels) {
    unsigned sum = 0;
    for (int i = 0; i < NVIEW; ++i) sum += pixels[i];
    return (double)sum / NVIEW;
}

/* Remove the common exposure shift so a global brightness change is not a scene change. */
static int changed_pixels(const uint8_t *previous, const uint8_t *current,
                          uint8_t *changed, double *median) {
    int histogram[511] = {0}, count = 0, lower = 0, upper = 0, total = 0;
    for (int i = 0; i < NVIEW; ++i) histogram[255 + current[i] - previous[i]]++;
    for (int i = 0; i < 511; ++i) {
        int next = total + histogram[i];
        if (total <= NVIEW / 2 - 1 && next > NVIEW / 2 - 1) lower = i - 255;
        if (total <= NVIEW / 2 && next > NVIEW / 2) { upper = i - 255; break; }
        total = next;
    }
    *median = (lower + upper) * .5;
    for (int i = 0; i < NVIEW; ++i) {
        changed[i] = abs((int)current[i] - previous[i] - (int)*median) > 22;
        count += changed[i];
    }
    return count;
}

/* Each camera view waits for persistent change and enough light before refreshing labels. */
unsigned terrain_mapper_request(TerrainMapper *mapper, const uint8_t *views, double now,
                                const int redraw_sensitivity[4], const int minimum_light[4]) {
    unsigned mask = 0;
    for (int q = 0; q < 4; ++q) {
        const uint8_t *view = views + q * NVIEW;
        int sensitivity = redraw_sensitivity[q], light = minimum_light[q];
        if (sensitivity < 1 || sensitivity > 10) sensitivity = 5;
        if (light < 0 || light > 255) light = 20;
        if (mean(view) < light) { mapper->first[q] = 0; continue; }
        if (!mapper->snapshot.mapped[q]) { mask |= 1u << q; continue; }

        /* Level 5 keeps the original 12 percent changed-area gate. */
        const int threshold = NVIEW * (22 - 2 * sensitivity) / 100;
        if (mean(view) < mapper->snapshot.quality[q] - 2) { mapper->first[q] = 0; continue; }
        uint8_t delta[NVIEW]; double median;
        int changed = changed_pixels(mapper->snapshot.previous[q], view, delta, &median);
        if (median >= 20) { mask |= 1u << q; continue; }
        if (changed < threshold) { mapper->first[q] = 0; continue; }

        int overlap = 0;
        for (int i = 0; i < NVIEW; ++i) overlap += mapper->pending[q][i] & delta[i];
        if (!mapper->first[q] || now - mapper->seen[q] > 3 || overlap < threshold) {
            mapper->first[q] = now;
            memcpy(mapper->pending[q], delta, NVIEW);
        } else {
            for (int i = 0; i < NVIEW; ++i) mapper->pending[q][i] &= delta[i];
            if (now - mapper->first[q] >= 15) mask |= 1u << q;
        }
        mapper->seen[q] = now;
    }
    return mask;
}

static void merge_changed_area(uint8_t *destination, const uint8_t *source,
                               const uint8_t *changed) {
    uint8_t expanded[NVIEW] = {0};
    for (int y = 0; y < VIEW_H; ++y) for (int x = 0; x < VIEW_W; ++x)
        if (changed[y * VIEW_W + x])
            for (int yy = y - 2; yy <= y + 2; ++yy) if (yy >= 0 && yy < VIEW_H)
                for (int xx = x - 2; xx <= x + 2; ++xx)
                    if (xx >= 0 && xx < VIEW_W) expanded[yy * VIEW_W + xx] = 1;

    for (int y = 0; y < 540; ++y) for (int x = 0; x < 960; ++x)
        if (expanded[(y / 6) * VIEW_W + x / 6])
            destination[y * 960 + x] = source[y * 960 + x];
}

void terrain_mapper_apply(TerrainMapper *mapper, const uint8_t *views,
                          const uint8_t *labels, unsigned mask,
                          const int minimum_light[4], double now) {
    for (int q = 0; q < 4; ++q) if (mask & (1u << q)) {
        const uint8_t *view = views + q * NVIEW;
        const uint8_t *source = labels + q * NMAP;
        uint8_t *destination = mapper->snapshot.labels + q * NMAP;
        double quality = mean(view), median;
        int light = minimum_light[q];
        if (light < 0 || light > 255) light = 20;
        if (quality < light || (mapper->snapshot.mapped[q] &&
                                quality <= mapper->snapshot.quality[q] - 8)) continue;

        uint8_t delta[NVIEW];
        int changed = mapper->snapshot.mapped[q]
            ? changed_pixels(mapper->snapshot.previous[q], view, delta, &median) : NVIEW;
        if (!mapper->snapshot.mapped[q] || quality >= mapper->snapshot.quality[q] + 3 ||
            changed >= .5 * NVIEW) {
            memcpy(destination, source, NMAP);
            mapper->snapshot.quality[q] = quality;
        } else if (changed >= .015 * NVIEW) {
            merge_changed_area(destination, source, delta);
        }
        memcpy(mapper->snapshot.previous[q], view, NVIEW);
        mapper->snapshot.mapped[q] = true;
    }
    mapper->ready = false;
    for (int q = 0; q < 4; ++q) mapper->ready |= mapper->snapshot.mapped[q];
    mapper->snapshot.saved_at = now;
    memset(mapper->first, 0, sizeof mapper->first);
}

bool terrain_mapper_restore(TerrainMapper *mapper, const SceneSnapshot *saved,
                            const uint8_t *views, double now) {
    /* Reuse maps after a brief stream interruption only if the visible scene still matches. */
    if (!saved || !isfinite(saved->saved_at) || now < saved->saved_at) return false;
    for (int q = 0; q < 4; ++q) {
        if (!saved->mapped[q]) continue;
        if (!isfinite(saved->quality[q]) || saved->quality[q] < 0 || saved->quality[q] > 255) return false;
        if (mean(views + q * NVIEW) < saved->quality[q] - 2) continue;
        uint8_t delta[NVIEW]; double median;
        if (changed_pixels(saved->previous[q], views + q * NVIEW, delta, &median) >= .15 * NVIEW)
            return false;
    }
    for (int i = 0; i < ALL_MAPS; ++i) if (saved->labels[i] >= 65) return false;
    mapper->snapshot = *saved;
    mapper->ready = false;
    for (int q = 0; q < 4; ++q) mapper->ready |= mapper->snapshot.mapped[q];
    return mapper->ready;
}

unsigned scene_request_quadrants(Scene *mapper, const uint8_t *views, double now,
                                 const int redraw_sensitivity[4], const int minimum_light[4]) {
    return terrain_mapper_request(mapper, views, now, redraw_sensitivity, minimum_light);
}

unsigned scene_request(Scene *mapper, const uint8_t *views, double now, int sensitivity) {
    const int redraw[4] = {sensitivity, sensitivity, sensitivity, sensitivity};
    const int minimum[4] = {0, 0, 0, 0};
    return terrain_mapper_request(mapper, views, now, redraw, minimum);
}

void scene_apply_quadrants(Scene *mapper, const uint8_t *views, const uint8_t *labels,
                           unsigned mask, const int minimum_light[4], double now) {
    terrain_mapper_apply(mapper, views, labels, mask, minimum_light, now);
}

void scene_apply(Scene *mapper, const uint8_t *views, const uint8_t *labels,
                 unsigned mask, double now) {
    const int minimum[4] = {0, 0, 0, 0};
    terrain_mapper_apply(mapper, views, labels, mask, minimum, now);
}

bool scene_recover(Scene *mapper, const SceneSnapshot *saved, const uint8_t *views, double now) {
    return terrain_mapper_restore(mapper, saved, views, now);
}
