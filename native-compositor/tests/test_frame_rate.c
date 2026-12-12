#include "core/frame_rate.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

static void defaults(const char *value) {
    double render=-1,output=-1;
    video_frame_intervals(value,false,&render,&output);
    assert(render==0 && output==0);
    video_frame_intervals(value,true,&render,&output);
    assert(fabs(render-1.0/30.0)<1e-12 && render==output);
}
int main(void) {
    defaults(NULL);defaults("");defaults("0");defaults("61");
    defaults("-1");defaults("nan");defaults("30x");defaults("999999999999999999999");
    for(unsigned rate=1;rate<=60;rate++) {
        char value[8];snprintf(value,sizeof value,"%u",rate);
        for(unsigned windows=0;windows<2;windows++) {
            double render=-1,output=-1;
            video_frame_intervals(value,windows!=0,&render,&output);
            assert(fabs(render-1.0/rate)<1e-12 && render==output);
        }
    }
    puts("Portable FPS defaults and all bounded overrides passed");
    return 0;
}
