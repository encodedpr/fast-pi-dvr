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
typedef struct StudioBaseSnapshot StudioBaseSnapshot;
VideoInput *video_input_open_raw(void);
/* Plain HTTP MJPEG, one immutable endpoint per reader. */
typedef struct {
    char host[254];
    char path[2049];
    unsigned port;
} VideoEndpoint;
int video_endpoint_parse(const char *url, VideoEndpoint *out);
VideoInput *video_input_open_endpoint(const VideoEndpoint *endpoint);
int video_input_read_jpeg(VideoInput *stream, unsigned char **out, size_t *len);
/* Non-null started_us selects a one-second live frame budget, measured
 * from the first multipart header byte on the GLib monotonic clock. */
int video_input_read_timed(VideoInput *stream,unsigned char **out,size_t *len,int64_t *started_us);
void video_input_close(VideoInput *stream);
int video_scene_views(const unsigned char *jpeg, size_t len, const unsigned char *direct,
                     int dw, int dh, unsigned char *out);
int video_inference_jpeg(const unsigned char *jpeg, size_t len, const unsigned char *direct,
                         int dw, int dh, unsigned char **out, size_t *outlen);
int video_is_green(const unsigned char *bgr, int width, int height);
void *video_renderer_new(void);
void video_renderer_free(void *renderer);
void video_renderer_reset(void *renderer);
void video_renderer_caption(void *renderer, const char *text);
#define VIDEO_PROFILE_JPEG_STATS_API 1
typedef struct {
    uint64_t hits, misses, encodes, retained_bytes;
} VideoProfileJpegStats;
/* Copy on the renderer's owning thread only, after render work has returned.
 * Counters survive cache resets; the native service publishes a locked copy. */
void video_renderer_profile_jpeg_stats(void *renderer, VideoProfileJpegStats *out);
int video_render(void *renderer, const unsigned char *jpeg, size_t len,
                 const unsigned char *labels, uint64_t map_generation,
                 const double *boxes, size_t count, unsigned char **out, size_t *outlen);
/* Optional clean camera output includes analytics but excludes captions/generic overlays.
 * Both analytics output arguments may be NULL to avoid the extra JPEG encode.
 * A successful display may have a NULL analytics buffer if its optional encode fails.
 * All successful buffers are independent and caller-owned (free). */
int video_render_pair(void *renderer, const unsigned char *jpeg, size_t len,
                      const unsigned char *labels, uint64_t map_generation,
                      const double *boxes, size_t count, unsigned char **out, size_t *outlen,
                      unsigned char **analytics, size_t *analytics_len);
/* Demand-only annotation variants: requested is a bitset of profile indexes
 * 0..7; each profile uses motion=1, terrain=2, people=4. Independent caller-owned
 * JPEG outputs may be null on optional encode failure. Analysis enablement is
 * unchanged; missing detections remain absent. */
int video_render_profiles(void *renderer, const unsigned char *jpeg, size_t len,
                      const unsigned char *labels, uint64_t map_generation,
                      const double *boxes, size_t count, unsigned char **out, size_t *outlen,
                      unsigned char **analytics, size_t *analytics_len,
                      unsigned requested, unsigned char **profiles, size_t *profile_lens);
#define VIDEO_RGB_PROFILE_API 1
#define VIDEO_PROFILE_RGB_WIDTH 1920
#define VIDEO_PROFILE_RGB_HEIGHT 1080
#define VIDEO_PROFILE_RGB_STRIDE (VIDEO_PROFILE_RGB_WIDTH*3)
#define VIDEO_PROFILE_RGB_BYTES ((size_t)VIDEO_PROFILE_RGB_STRIDE*VIDEO_PROFILE_RGB_HEIGHT)
/* RGB8 is a fixed top-down, tightly packed copy of the annotated pixels.
 * JPEG and RGB demand are independent; RGB-only profiles perform no JPEG
 * encode. Every returned buffer is independent and caller-owned (free). */
int video_render_profiles_rgb(void *renderer, const unsigned char *jpeg, size_t len,
                      const unsigned char *labels, uint64_t map_generation,
                      const double *boxes, size_t count, unsigned char **out, size_t *outlen,
                      unsigned char **analytics, size_t *analytics_len,
                      unsigned requested, unsigned char **profiles, size_t *profile_lens,
                      unsigned rgb_requested, unsigned char **rgb_profiles, size_t *rgb_lens);
/* A retained immutable native-base plan supplies the exact annotation profile
 * and baked plates. Only the final base display uses quality90/420; unrelated
 * JPEG/RGB consumers retain their independent legacy profile contracts. */
int video_render_profiles_base(void *renderer, const unsigned char *jpeg, size_t len,
                      const unsigned char *labels, uint64_t map_generation,
                      const double *boxes, size_t count, unsigned char **out, size_t *outlen,
                      unsigned char **analytics, size_t *analytics_len,
                      unsigned requested, unsigned char **profiles, size_t *profile_lens,
                      unsigned rgb_requested, unsigned char **rgb_profiles, size_t *rgb_lens,
                      const StudioBaseSnapshot *base);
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
