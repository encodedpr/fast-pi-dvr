#pragma once
#include <stddef.h>

#ifdef __cplusplus
namespace cv { class Mat; }
void image_overlay_draw(cv::Mat &image, double now);
extern "C" {
#endif
int image_overlay_apply(const char *json, size_t length, double now, char *error, size_t error_size);
char *image_overlay_list(double now);
#ifdef __cplusplus
}
#endif
