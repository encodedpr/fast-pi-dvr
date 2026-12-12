#pragma once
#include <stddef.h>

inline bool video_jpeg_size(const unsigned char *jpg,size_t size,int width,int height) {
    if (!jpg || size<4 || size>12*1024*1024 || jpg[0]!=255 || jpg[1]!=216) return false;
    // Verify dimensions before asking the JPEG decoder to allocate the frame.
    for(size_t p=2;p+4<=size;) {
        if(jpg[p++]!=255) return false;
        while(p<size && jpg[p]==255) ++p;
        if(p+3>size) return false;
        int marker=jpg[p++], n=(jpg[p]<<8)|jpg[p+1];
        if(n<2 || size-p<(size_t)n || marker==0xda || marker==0xd9) return false;
        if(marker>=0xc0 && marker<=0xcf && marker!=0xc4 && marker!=0xc8 && marker!=0xcc) {
            return n>=8 && ((jpg[p+3]<<8)|jpg[p+4])==height && ((jpg[p+5]<<8)|jpg[p+6])==width;
        }
        p+=n;
    }
    return false;
}
