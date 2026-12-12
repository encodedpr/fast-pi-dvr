/* Run the real motion worker against two owned frames without a stream or broker. */
#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include <time.h>
static int fixture_clock_gettime(clockid_t clock_id, struct timespec *value);

#define clock_gettime fixture_clock_gettime
#define video_input_open_raw fixture_video_input_open_raw
#define video_input_read_jpeg fixture_video_input_read_jpeg
#define video_input_close fixture_video_input_close
#define video_motion_jpeg fixture_video_motion_jpeg
#define motion_mqtt_publish_availability fixture_publish_availability
#define motion_mqtt_publish_state fixture_publish_state
#define motion_mqtt_publish_quadrant fixture_publish_quadrant
#define main tracker_program_main
#include "workers/motion/motion_tracker.c"
#undef main
#undef clock_gettime
#undef video_input_open_raw
#undef video_input_read_jpeg
#undef video_input_close
#undef video_motion_jpeg
#undef motion_mqtt_publish_availability
#undef motion_mqtt_publish_state
#undef motion_mqtt_publish_quadrant

static int input_token;
static unsigned frames_read, detections, opens, closes;
static bool disable_after_motion, published_state, published_quadrants[4];
static double fixture_now;

static int fixture_clock_gettime(clockid_t clock_id, struct timespec *value) {
    g_assert_cmpint(clock_id, ==, CLOCK_MONOTONIC);
    value->tv_sec = (time_t)fixture_now;
    value->tv_nsec = (long)((fixture_now - value->tv_sec) * 1000000000.0);
    return 0;
}

VideoInput *fixture_video_input_open_raw(void) {
    ++opens;
    g_assert_cmpuint(opens, ==, 1);
    return (VideoInput *)&input_token;
}

int fixture_video_input_read_jpeg(VideoInput *stream, unsigned char **out, size_t *length) {
    g_assert_true(stream == (VideoInput *)&input_token);
    *out = NULL;
    *length = 0;
    if (frames_read == 2) {
        /* Observe before stream closure resets all worker state and publishes off. */
        g_assert_cmpuint(detections, ==, 2);
        g_assert_true(atomic_load(&motion_stream_active));
        g_assert_cmpint(atomic_load(&motion_quadrant_detected[0]), ==, !disable_after_motion);
        g_assert_cmpint(atomic_load(&motion_detected), ==, !disable_after_motion);
        g_assert_cmpint(published_quadrants[0], ==, !disable_after_motion);
        g_assert_cmpint(published_state, ==, !disable_after_motion);
        for (int quadrant = 1; quadrant < 4; ++quadrant)
            g_assert_false(atomic_load(&motion_quadrant_detected[quadrant]));
        stopping = 1;
        return -1;
    }
    if (frames_read == 1) {
        g_assert_true(atomic_load(&motion_quadrant_detected[0]));
        g_assert_true(atomic_load(&motion_detected));
        if (disable_after_motion) settings.sensitivity[0] = 0;
    }
    fixture_now = 10.0 + frames_read * 0.125;
    ++frames_read;
    *out = malloc(1);
    g_assert_nonnull(*out);
    (*out)[0] = (unsigned char)frames_read;
    *length = 1;
    return 0;
}

void fixture_video_input_close(VideoInput *stream) {
    g_assert_true(stream == (VideoInput *)&input_token);
    ++closes;
}

int fixture_video_motion_jpeg(VideoMotion *detector, const unsigned char *jpeg,
                             size_t length, const int sensitivity[4], int detected[4]) {
    (void)detector;
    g_assert_cmpuint(length, ==, 1);
    g_assert_cmpuint(jpeg[0], ==, detections + 1);
    g_assert_cmpint(sensitivity[0], ==, detections && disable_after_motion ? 0 : 5);
    memset(detected, 0, 4 * sizeof detected[0]);
    detected[0] = detections == 0;
    ++detections;
    return 0;
}

void fixture_publish_availability(const MotionMqtt *config, MqttClient *client, bool available) {
    (void)config;
    (void)client;
    (void)available;
}

void fixture_publish_state(const MotionMqtt *config, MqttClient *client, bool detected) {
    (void)config;
    (void)client;
    published_state = detected;
}

void fixture_publish_quadrant(const MotionMqtt *config, MqttClient *client,
                             int quadrant, bool detected) {
    (void)config;
    (void)client;
    g_assert_cmpint(quadrant, >=, 0);
    g_assert_cmpint(quadrant, <, 4);
    published_quadrants[quadrant] = detected;
}

static void run_case(bool disable) {
    frames_read = detections = opens = closes = 0;
    fixture_now = 10.0;
    disable_after_motion = disable;
    published_state = false;
    memset(published_quadrants, 0, sizeof published_quadrants);
    stopping = 0;
    settings = default_settings();
    settings.mqtt_enabled = false;
    settings.update_rate_hz = 10;
    for (int quadrant = 0; quadrant < 4; ++quadrant) {
        settings.sensitivity[quadrant] = 5;
        atomic_store(&motion_quadrant_detected[quadrant], false);
    }
    motion_worker(NULL);
    g_assert_cmpuint(frames_read, ==, 2);
    g_assert_cmpuint(detections, ==, 2);
    g_assert_cmpuint(closes, ==, 1);
}

static void test_disable_clears_recent_motion(void) { run_case(true); }
static void test_enabled_retains_recent_motion(void) { run_case(false); }

int main(int argc, char **argv) {
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/motion/zero-clears-recent-hold", test_disable_clears_recent_motion);
    g_test_add_func("/motion/enabled-retains-recent-hold", test_enabled_retains_recent_motion);
    return g_test_run();
}
