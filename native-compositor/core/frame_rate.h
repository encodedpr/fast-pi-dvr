#ifndef VIDEO_FRAME_RATE_H
#define VIDEO_FRAME_RATE_H

#include <stdbool.h>

/* Zero means source-driven delivery with no artificial presentation cap. */
static inline unsigned video_target_fps(const char *value) {
    unsigned rate=0;
    if(!value || !*value)return 0;
    for(const char *p=value;*p;p++) {
        if(*p<'0' || *p>'9')return 0;
        rate=rate*10+(unsigned)(*p-'0');
        if(rate>60)return 0;
    }
    return rate;
}

static inline void video_frame_intervals(const char *value,bool windows,
                                         double *render,double *output) {
    const unsigned rate=video_target_fps(value);
    *render=rate?1.0/rate:windows?1.0/30.0:0;
    *output=*render;
}

#endif
