#include "workers/terrain/terrain_mapper.h"
#include <assert.h>
#include <string.h>
static TerrainMapper a,b;
static uint8_t views[4*NVIEW], labels[ALL_MAPS];
static const int redraw[4] = {5,5,5,5}, minimum[4] = {0,0,0,0};
int main(void) {
    memset(views, 45, sizeof views);
    assert(terrain_mapper_request(&a,views,100,redraw,minimum)==15);
    terrain_mapper_apply(&a,views,labels,15,minimum,100);
    memset(views,10,NVIEW);
    memset(views+NVIEW,90,NVIEW);
    /* A brighter view refreshes immediately; it has no historical 600s gate. */
    assert(terrain_mapper_request(&a,views,699,redraw,minimum)==2);
    assert(terrain_mapper_request(&a,views,700,redraw,minimum)==2);
    terrain_mapper_apply(&a,views,labels,2,minimum,700);
    assert(a.snapshot.quality[0]==45 && a.snapshot.quality[1]==90);
    memset(views+2*NVIEW,120,NVIEW/4);
    for(int i=0;i<15;i++) assert(terrain_mapper_request(&a,views,1400+i,redraw,minimum)==0);
    assert(terrain_mapper_request(&a,views,1415,redraw,minimum)==4);
    assert(!terrain_mapper_restore(&b,&a.snapshot,views,1001));
    assert(!terrain_mapper_restore(&b,&a.snapshot,views,750));
    memcpy(views,a.snapshot.previous,sizeof views);
    assert(terrain_mapper_restore(&b,&a.snapshot,views,750));
    return 0;
}
