#include "terrain_cache.h"

#include <stdlib.h>
#include <string.h>

TerrainCache *terrain_cache_new(void) {
    return calloc(1, sizeof(TerrainCache));
}

void terrain_cache_free(TerrainCache *cache) {
    free(cache);
}

void terrain_cache_clear(TerrainCache *cache) {
    if (cache) memset(cache, 0, sizeof *cache);
}

bool terrain_cache_valid(const TerrainCache *cache) {
    return cache && cache->valid;
}

const SceneSnapshot *terrain_cache_get(const TerrainCache *cache) {
    return terrain_cache_valid(cache) ? &cache->snapshot : NULL;
}

bool terrain_cache_store(TerrainCache *cache, const SceneSnapshot *snapshot) {
    if (!cache || !snapshot) return false;
    cache->snapshot = *snapshot;
    cache->valid = true;
    return true;
}
