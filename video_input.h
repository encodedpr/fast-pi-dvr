#ifndef VIDEO_INPUT_H
#define VIDEO_INPUT_H
#include <stddef.h>
#include <stdint.h>
#define NANODET_MIN_SCORE 0.10
#ifdef __cplusplus
extern "C" {
#endif
/* These routines return 0 on success. All output JPEGs belong to the caller (free). */
typedef struct VideoInput VideoInput;
VideoInput *video_input_open_raw(void);
int video_input_read_jpeg(VideoInput *stream, unsigned char **out, size_t *len);
void video_input_close(VideoInput *stream);
int video_scene_views(const unsigned char *jpeg, size_t len, const unsigned char *direct,
                     int dw, int dh, unsigned char *out);
int video_inference_jpeg(const unsigned char *jpeg, size_t len, const unsigned char *direct,
                         int dw, int dh, unsigned char **out, size_t *outlen);
int video_is_green(const unsigned char *bgr, int width, int height);
void *video_renderer_new(void);
void video_renderer_free(void *renderer);
void video_renderer_reset(void *renderer);
int video_render(void *renderer, const unsigned char *jpeg, size_t len,
                 const unsigned char *labels, uint64_t map_generation,
                 const double *boxes, size_t count, unsigned char **out, size_t *outlen);
int video_unavailable(unsigned char **out, size_t *outlen);

/* Pixel operations shared with the OpenCV codec and contour adapter. */
typedef struct {
    uint8_t previous[320*180];
    uint8_t older[320*180];
    int initialized;
} VideoMotion;
void video_motion(VideoMotion *state, const uint8_t *bgr320, uint8_t *mask320,
                  const int sensitivity[4]);
int video_motion_jpeg(VideoMotion *state, const unsigned char *jpeg, size_t len,
                      const int sensitivity[4], int detected[4]);
void video_mask_labels(uint8_t *mask, int width, int height, int index);
#ifdef __cplusplus
}
#endif
#endif
