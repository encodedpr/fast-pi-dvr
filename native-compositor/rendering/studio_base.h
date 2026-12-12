#ifndef STUDIO_BASE_H
#define STUDIO_BASE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define STUDIO_BASE_API "studio-base-v1"
#define STUDIO_BASE_WIDTH 1920
#define STUDIO_BASE_HEIGHT 1080
#define STUDIO_BASE_MAX_PLATES 8
#define STUDIO_BASE_MAX_BODY 786432
#define STUDIO_BASE_MAX_PNG 131072
#define STUDIO_BASE_MAX_PIXELS (1920u * 1080u)
#define STUDIO_BASE_MAX_JPEG 524288
#define STUDIO_BASE_MIN_LEASE_MS 500
#define STUDIO_BASE_MAX_LEASE_MS 3000

typedef struct StudioBaseRequest StudioBaseRequest;
typedef struct StudioBaseSnapshot StudioBaseSnapshot;

#ifdef __cplusplus
namespace cv { class Mat; }
/* Snapshot plates are immutable, straight-alpha BGRA; this function performs
 * Pillow-compatible integer blending without generic native text/GPS styles. */
void studio_base_draw(cv::Mat &image, const StudioBaseSnapshot *snapshot);
extern "C" {
#endif

/* Initialize once before HTTP/render threads start. instance is 32 lower hex.
 * Mutations, expiry and commit are serialized by the service publication lock.
 * The module never acquires that lock itself or performs HTTP/network I/O. */
void studio_base_initialize(const char *instance);
/* Return HTTP-style status: 200 success; 400 invalid, 409 conflict,
 * 413 bounded-resource failure, or 503 unavailable fresh source. */
int studio_base_prepare(const char *json, size_t length, StudioBaseRequest **out,
                        char *error, size_t error_size);
int studio_base_commit(StudioBaseRequest *request, double now,
                       uint64_t capture_epoch, bool source_available,
                       char *error, size_t error_size);
void studio_base_request_free(StudioBaseRequest *request);
void studio_base_expire(double now);
void studio_base_invalidate(const char *reason);
/* Allocated with g_malloc; caller g_free. Core adds source/timing/counters. */
char *studio_base_state(double now);
uint64_t studio_base_revision(void);

/* Demand is a bitset of annotation-profile indexes. Read-only calls do not
 * acquire devices, refresh leases or mutate expiry/revision state. */
unsigned studio_base_demand(double now);
StudioBaseSnapshot *studio_base_acquire(double now, uint64_t capture_epoch);
void studio_base_release(StudioBaseSnapshot *snapshot);
bool studio_base_snapshot_current(const StudioBaseSnapshot *snapshot,
                                  double now, uint64_t capture_epoch);
unsigned studio_base_snapshot_profile(const StudioBaseSnapshot *snapshot);
uint64_t studio_base_snapshot_generation(const StudioBaseSnapshot *snapshot);
const char *studio_base_snapshot_instance(const StudioBaseSnapshot *snapshot);
const char *studio_base_snapshot_owner(const StudioBaseSnapshot *snapshot);

#ifdef __cplusplus
}
#endif
#endif
