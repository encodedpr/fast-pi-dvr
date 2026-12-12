/* Exercise the tracker's real persistence path without starting MQTT or workers. */
#define main tracker_program_main
#include "workers/motion/motion_tracker.c"
#undef main

#include <glib/gstdio.h>
#ifdef _WIN32
#include <windows.h>
#endif

typedef struct {
    char *directory;
    char *path;
} SettingsFixture;

static void fixture_setup(SettingsFixture *fixture, gconstpointer unused) {
    (void)unused;
    GError *error = NULL;
    fixture->directory = g_dir_make_tmp("video-composer-settings-XXXXXX", &error);
    g_assert_no_error(error);
    g_assert_nonnull(fixture->directory);
    fixture->path = g_build_filename(fixture->directory, "settings.conf", NULL);
    g_assert_true(g_setenv("VIDEO_COMPOSER_SETTINGS", fixture->path, TRUE));
    settings = default_settings();
}

static void fixture_teardown(SettingsFixture *fixture, gconstpointer unused) {
    (void)unused;
    char *temporary = g_strconcat(fixture->path, ".tmp", NULL);
    g_assert_false(g_file_test(temporary, G_FILE_TEST_EXISTS));
    if (g_file_test(fixture->path, G_FILE_TEST_EXISTS))
        g_assert_cmpint(g_remove(fixture->path), ==, 0);
    g_assert_cmpint(g_rmdir(fixture->directory), ==, 0);
    g_free(temporary);
    g_free(fixture->path);
    g_free(fixture->directory);
}

static void test_create(SettingsFixture *fixture, gconstpointer unused) {
    (void)fixture;
    (void)unused;
    Settings next = default_settings();
    next.mqtt_enabled = false;
    next.sensitivity[2] = 9;
    g_assert_true(save_settings(&next));
    Settings loaded = load_settings();
    g_assert_false(loaded.mqtt_enabled);
    g_assert_cmpint(loaded.sensitivity[2], ==, 9);
}

static void test_replace_existing(SettingsFixture *fixture, gconstpointer unused) {
    (void)unused;
    g_assert_true(g_file_set_contents(fixture->path, "mqtt_enabled=off\n", -1, NULL));
    Settings next = default_settings();
    next.mqtt_enabled = false;
    next.person_distance_scale_px_m = 2345;
    g_assert_true(save_settings(&next));
    Settings loaded = load_settings();
    g_assert_cmpint(loaded.person_distance_scale_px_m, ==, 2345);
    /* Startup rewrites settings even when nothing changed. */
    g_assert_true(save_settings(&loaded));
}

static void test_update_existing(SettingsFixture *fixture, gconstpointer unused) {
    (void)fixture;
    (void)unused;
    g_assert_true(save_settings(&settings));
    Settings next = settings;
    next.sensitivity[0] = 8;
    next.person_sensitivity[3] = 7;
    g_assert_true(update_settings(next));
    Settings active = current_settings();
    Settings loaded = load_settings();
    g_assert_cmpint(active.sensitivity[0], ==, 8);
    g_assert_cmpint(loaded.sensitivity[0], ==, 8);
    g_assert_cmpint(loaded.person_sensitivity[3], ==, 7);
}

static void test_non_ascii_path(SettingsFixture *fixture, gconstpointer unused) {
    (void)unused;
    g_free(fixture->path);
    fixture->path = g_build_filename(fixture->directory, "settings-\303\251.conf", NULL);
    g_assert_true(g_setenv("VIDEO_COMPOSER_SETTINGS", fixture->path, TRUE));
    g_assert_true(g_file_set_contents(fixture->path, "mqtt_enabled=off\n", -1, NULL));
    Settings next = default_settings();
    next.mqtt_enabled = false;
    next.person_distance_scale_px_m = 2345;
    g_assert_true(save_settings(&next));
    Settings loaded = load_settings();
    g_assert_cmpint(loaded.person_distance_scale_px_m, ==, 2345);
}

static void test_failed_replace(SettingsFixture *fixture, gconstpointer unused) {
    (void)unused;
    g_assert_true(save_settings(&settings));
    gchar *before = NULL;
    g_assert_true(g_file_get_contents(fixture->path, &before, NULL, NULL));
#ifdef _WIN32
    /* A reader denying delete sharing must prevent replacement, not lose the file. */
    HANDLE reader = CreateFileA(fixture->path, GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    g_assert_true(reader != INVALID_HANDLE_VALUE);
    Settings next = settings;
    next.sensitivity[0] = 9;
    g_assert_false(update_settings(next));
    g_assert_true(CloseHandle(reader));
    gchar *after = NULL;
    g_assert_true(g_file_get_contents(fixture->path, &after, NULL, NULL));
    g_assert_cmpstr(after, ==, before);
    g_assert_cmpint(current_settings().sensitivity[0], ==, settings.sensitivity[0]);
    g_assert_cmpint(current_settings().sensitivity[0], ==, 5);
    g_free(after);
#else
    /* A directory cannot be replaced by the serialized settings file. */
    char *blocked = g_build_filename(fixture->directory, "blocked", NULL);
    g_assert_cmpint(g_mkdir(blocked, 0700), ==, 0);
    g_assert_true(g_setenv("VIDEO_COMPOSER_SETTINGS", blocked, TRUE));
    g_assert_false(save_settings(&settings));
    g_assert_true(g_file_test(blocked, G_FILE_TEST_IS_DIR));
    g_assert_cmpint(g_rmdir(blocked), ==, 0);
    g_assert_true(g_setenv("VIDEO_COMPOSER_SETTINGS", fixture->path, TRUE));
    g_free(blocked);
#endif
    g_free(before);
}

static void test_zero_disables_quadrants(SettingsFixture *fixture,gconstpointer unused) {
    (void)fixture;(void)unused;
    Settings next=default_settings();next.sensitivity[0]=0;next.person_sensitivity[0]=0;
    g_assert_true(save_settings(&next));Settings loaded=load_settings();
    g_assert_cmpint(loaded.sensitivity[0],==,0);
    g_assert_cmpint(loaded.person_sensitivity[0],==,0);
    MotionMqtt motion={0};PersonMqtt person={.enabled=true};
    strcpy(motion.sensitivity_command[0],"fixture/motion/q1");
    strcpy(person.sensitivity_command[0],"fixture/person/q1");
    g_assert_cmpint(motion_mqtt_parse_command(&motion,"fixture/motion/q1","0").type,==,MOTION_MQTT_SET_SENSITIVITY);
    g_assert_cmpint(person_mqtt_parse_command(&person,"fixture/person/q1","0").type,==,PERSON_MQTT_SET_SENSITIVITY);
    g_assert_cmpint(motion_mqtt_parse_command(&motion,"fixture/motion/q1","-1").type,==,MOTION_MQTT_NO_COMMAND);
    g_assert_cmpint(person_mqtt_parse_command(&person,"fixture/person/q1","11").type,==,PERSON_MQTT_NO_COMMAND);
}

static unsigned moving_pixels(int level) {
    VideoMotion state={0};static uint8_t rgb[320*180*3],mask[320*180];
    const int levels[4]={level,0,0,0};unsigned total=0;
    for(int frame=0;frame<8;frame++) {
        memset(rgb,32,sizeof rgb);
        for(int y=30;y<65;y++)for(int x=35+frame*3;x<70+frame*3;x++)
            for(int channel=0;channel<3;channel++)rgb[(y*320+x)*3+channel]=220;
        video_motion(&state,rgb,mask,levels);
        for(size_t i=0;i<sizeof mask;i++)total+=mask[i]!=0;
    }
    return total;
}
static void test_zero_motion_pixels(SettingsFixture *fixture,gconstpointer unused) {
    (void)fixture;(void)unused;
    g_assert_cmpuint(moving_pixels(5),>,0);
    g_assert_cmpuint(moving_pixels(0),==,0);
}

int main(int argc, char **argv) {
    g_test_init(&argc, &argv, NULL);
#define SETTINGS_TEST(name, function) \
    g_test_add(name, SettingsFixture, NULL, fixture_setup, function, fixture_teardown)
    SETTINGS_TEST("/settings/create", test_create);
    SETTINGS_TEST("/settings/replace-existing", test_replace_existing);
    SETTINGS_TEST("/settings/update-existing", test_update_existing);
    SETTINGS_TEST("/settings/non-ascii-path", test_non_ascii_path);
    SETTINGS_TEST("/settings/failed-replace-preserves-original", test_failed_replace);
    SETTINGS_TEST("/settings/zero-disables-quadrants", test_zero_disables_quadrants);
    SETTINGS_TEST("/settings/zero-motion-pixels", test_zero_motion_pixels);
    return g_test_run();
}
