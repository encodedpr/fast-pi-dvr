#pragma once

#include "terrain_mapper.h"

typedef struct {
    bool valid;
    SceneSnapshot snapshot;
} TerrainCache;

TerrainCache *terrain_cache_new(void);
void terrain_cache_free(TerrainCache *);
void terrain_cache_clear(TerrainCache *);
bool terrain_cache_valid(const TerrainCache *);
const SceneSnapshot *terrain_cache_get(const TerrainCache *);
bool terrain_cache_store(TerrainCache *, const SceneSnapshot *);
