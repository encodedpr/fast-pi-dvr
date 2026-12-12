#pragma once
#include <stddef.h>

#ifdef __cplusplus
namespace cv { class Mat; }
struct ImageOverlayBaseAdmission {
    unsigned used_slots;
    unsigned unmanaged_visible_count;
    bool available;
};
/* Native-base transactions call these without holding their private plan mutex.
 * The service publication lock serializes commit with legacy overlay mutation. */
ImageOverlayBaseAdmission image_overlay_base_admission(unsigned plate_count, double now);
void image_overlay_retire_studio_canvas(void);
void image_overlay_commit_studio_canvas(const cv::Mat &pixels,
                                      const unsigned char *jpeg, size_t length,
                                      double now, double expires);
void image_overlay_draw(cv::Mat &image, double now);
// Returns an independent malloc-owned JPEG candidate from one immutable scene snapshot.
// Caller must validate its codec metadata eligibility before forwarding it.
bool image_overlay_copy_full_jpeg(double now, unsigned char **out, size_t *length);
extern "C" {
#endif
int image_overlay_apply(const char *json, size_t length, double now, char *error, size_t error_size);
/* Decode outside the publication lock; serialize only accepted mutations.
 * publication_mutex points to the native service's GMutex. */
int image_overlay_apply_serialized(const char *json, size_t length, double now,
                                   char *error, size_t error_size,
                                   void *publication_mutex);
char *image_overlay_list(double now);
#ifdef __cplusplus
}
#endif
