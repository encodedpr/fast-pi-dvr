#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef void (*GridPublish)(const unsigned char *jpeg,size_t size,unsigned active,double oldest_at);
int video_grid_configure(unsigned display_port,unsigned raw_port);
void video_grid_run(double period,GridPublish publish);
#ifdef __cplusplus
}
#endif
