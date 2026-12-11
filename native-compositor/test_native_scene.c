#include "native_scene.h"
#include <assert.h>
#include <string.h>
static Scene a,b;
static uint8_t views[4*NVIEW], labels[ALL_MAPS];
int main(void) {
    memset(views, 45, sizeof views);
    assert(scene_request(&a,views,100,5)==15);
    scene_apply(&a,views,labels,15,100);
    memset(views,10,NVIEW);
    memset(views+NVIEW,90,NVIEW);
    /* A brighter view refreshes immediately; it has no historical 600s gate. */
    assert(scene_request(&a,views,699,5)==2);
    assert(scene_request(&a,views,700,5)==2);
    scene_apply(&a,views,labels,2,700);
    assert(a.snapshot.quality[0]==45 && a.snapshot.quality[1]==90);
    memset(views+2*NVIEW,120,NVIEW/4);
    for(int i=0;i<15;i++) assert(scene_request(&a,views,1400+i,5)==0);
    assert(scene_request(&a,views,1415,5)==4);
    assert(!scene_recover(&b,&a.snapshot,views,1001));
    assert(!scene_recover(&b,&a.snapshot,views,750));
    memcpy(views,a.snapshot.previous,sizeof views);
    assert(scene_recover(&b,&a.snapshot,views,750));
    return 0;
}
