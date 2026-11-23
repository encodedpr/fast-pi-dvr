#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { VIEW_W = 160, VIEW_H = 90, NVIEW = VIEW_W * VIEW_H,
       NMAP = 960 * 540, ALL_MAPS = 4 * NMAP };

/* Saved scene labels and the small comparison images used to decide when to refresh them. */
typedef struct {
    double saved_at;
    double quality[4];
    bool mapped[4];
    uint8_t previous[4][NVIEW];
    uint8_t labels[ALL_MAPS];
} SceneSnapshot;

typedef struct {
    SceneSnapshot snapshot;
    double first[4], seen[4];
    bool ready;
    uint8_t pending[4][NVIEW];
} TerrainMapper;

unsigned terrain_mapper_request(TerrainMapper *, const uint8_t *, double now,
                                const int redraw_sensitivity[4], const int minimum_light[4]);
void terrain_mapper_apply(TerrainMapper *, const uint8_t *, const uint8_t *, unsigned mask,
                          const int minimum_light[4], double now);
bool terrain_mapper_restore(TerrainMapper *, const SceneSnapshot *, const uint8_t *, double now);

/* Keep the earlier names for the small native scene checks and existing callers. */
typedef TerrainMapper Scene;
unsigned scene_request_quadrants(Scene *, const uint8_t *, double now,
                                 const int redraw_sensitivity[4], const int minimum_light[4]);
unsigned scene_request(Scene *, const uint8_t *, double now, int sensitivity);
void scene_apply_quadrants(Scene *, const uint8_t *, const uint8_t *, unsigned mask,
                           const int minimum_light[4], double now);
void scene_apply(Scene *, const uint8_t *, const uint8_t *, unsigned mask, double now);
bool scene_recover(Scene *, const SceneSnapshot *, const uint8_t *, double now);
