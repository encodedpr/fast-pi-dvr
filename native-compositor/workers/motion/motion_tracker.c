#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "sources/video_input.h"
#include "integrations/mqtt/mqtt.h"
#include "integrations/mqtt/motion_mqtt.h"
#include "integrations/mqtt/person_mqtt.h"
#include "integrations/mqtt/terrain_mqtt.h"

#include <gio/gio.h>
#include <json-c/json.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifndef _WIN32
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#endif
#ifdef _WIN32
#include <io.h>
#include <windows.h>
#include "platform/windows/windows_file_replace.h"
#define fsync _commit
#endif

/* The runner can point both native processes at one config directory. */
static const char *runtime_path(const char *variable, const char *fallback) {
    const char *value = getenv(variable);
    return value && *value ? value : fallback;
}
#define SETTINGS_PATH runtime_path("VIDEO_COMPOSER_SETTINGS", "settings.conf")
#define TOPICS_PATH runtime_path("VIDEO_COMPOSER_TOPICS", "topics.conf")
#define LEGACY_ENABLED_PATH runtime_path("VIDEO_COMPOSER_LEGACY_ENABLED", "enabled")

typedef struct {
    char raw_bind_address[64];
    int raw_port;
    char overlay_bind_address[64];
    int overlay_port;
    bool tracker_enabled;
    bool contours_enabled;
    bool segmentation_enabled;
    bool person_tracker_enabled;
    bool mqtt_enabled;
    int scene_sensitivity; /* legacy setting used only while migrating old files */
    int terrain_redraw_sensitivity[4];
    int terrain_minimum_light[4];
    int sensitivity[4];
    int person_sensitivity[4];
    int person_distance_scale_px_m;
    int update_rate_hz;
} Settings;

static pthread_mutex_t settings_mutex = PTHREAD_MUTEX_INITIALIZER;
static Settings settings;
static MotionMqtt motion_mqtt;
static TerrainMqtt terrain_mqtt;
static PersonMqtt person_mqtt;
static MqttClient mqtt_client;
static volatile sig_atomic_t stopping;
#ifndef _WIN32
static int control_listener = -1;
static const char control_socket_path[] = "/run/user/1000/encodedpi-motion-controls.sock";
#endif
static atomic_bool motion_stream_active;
static atomic_bool motion_detected;
static atomic_bool motion_quadrant_detected[4];
static atomic_bool people_detected;
static atomic_bool people_quadrant_detected[4];
static atomic_bool people_status_active;

static void log_message(const char *message) {
    fprintf(stderr, "motion-tracker: %s\n", message);
}

static double monotonic_seconds(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec + now.tv_nsec / 1000000000.0;
}

static void sleep_milliseconds(long milliseconds) {
    struct timespec delay = {milliseconds / 1000, (milliseconds % 1000) * 1000000};
    while (nanosleep(&delay, &delay) != 0 && !stopping) { }
}

static bool parse_switch(const char *value, bool fallback) {
    if (!strcmp(value, "on")) return true;
    if (!strcmp(value, "off")) return false;
    return fallback;
}

static int bounded_int(const char *value, int low, int high, int fallback) {
    char *end = NULL;
    long parsed = strtol(value, &end, 10);
    if (end == value || *end || parsed < low || parsed > high) return fallback;
    return (int)parsed;
}

static Settings default_settings(void) {
    return (Settings){
        .raw_bind_address = "0.0.0.0",
        .raw_port = 8090,
        .overlay_bind_address = "0.0.0.0",
        .overlay_port = 8095,
        .tracker_enabled = true,
        .contours_enabled = true,
        .segmentation_enabled = false,
        .person_tracker_enabled = true,
        .mqtt_enabled = true,
        .scene_sensitivity = 5,
        .terrain_redraw_sensitivity = {5, 5, 5, 5},
        .terrain_minimum_light = {20, 20, 20, 20},
        .sensitivity = {5, 5, 5, 5},
        .person_sensitivity = {5, 5, 5, 5},
        .person_distance_scale_px_m = 1000,
        .update_rate_hz = 10,
    };
}

static Settings load_settings(void) {
    /* Missing or invalid values fall back to safe defaults; quadrant values override shared sensitivity. */
    Settings result = default_settings();
    FILE *file = fopen(SETTINGS_PATH, "r");
    if (!file) {
        file = fopen(LEGACY_ENABLED_PATH, "r");
        if (file) {
            char value[32] = {0};
            if (fgets(value, sizeof value, file)) {
                value[strcspn(value, "\r\n")] = '\0';
                result.tracker_enabled = parse_switch(value, true);
            }
            fclose(file);
        }
        return result;
    }

    char line[128];
    int shared_sensitivity = 5;
    bool quadrant_set[4] = {false, false, false, false};
    bool person_quadrant_set[4] = {false, false, false, false};
    bool terrain_redraw_set[4] = {false, false, false, false};
    bool terrain_light_set[4] = {false, false, false, false};
    while (fgets(line, sizeof line, file)) {
        char *equals = strchr(line, '=');
        if (!equals) continue;
        *equals++ = '\0';
        equals[strcspn(equals, "\r\n")] = '\0';

        if (!strcmp(line, "raw_bind_address")) {
            if (*equals && strlen(equals) < sizeof result.raw_bind_address)
                snprintf(result.raw_bind_address, sizeof result.raw_bind_address, "%s", equals);
        } else if (!strcmp(line, "raw_port")) {
            result.raw_port = bounded_int(equals, 1, 65535, result.raw_port);
        } else if (!strcmp(line, "overlay_bind_address")) {
            if (*equals && strlen(equals) < sizeof result.overlay_bind_address)
                snprintf(result.overlay_bind_address, sizeof result.overlay_bind_address, "%s", equals);
        } else if (!strcmp(line, "overlay_port")) {
            result.overlay_port = bounded_int(equals, 1, 65535, result.overlay_port);
        } else if (!strcmp(line, "enabled")) {
            result.tracker_enabled = parse_switch(equals, true);
        } else if (!strcmp(line, "motion_overlay_enabled")) {
            result.contours_enabled = parse_switch(equals, true);
        } else if (!strcmp(line, "segmentation_enabled")) {
            result.segmentation_enabled = parse_switch(equals, false);
        } else if (!strcmp(line, "person_tracker_enabled")) {
            result.person_tracker_enabled = parse_switch(equals, true);
        } else if (!strcmp(line, "mqtt_enabled")) {
            result.mqtt_enabled = parse_switch(equals, true);
        } else if (!strcmp(line, "person_distance_scale_px_m")) {
            result.person_distance_scale_px_m = bounded_int(equals, 1, 100000, 1000);
        } else if (!strcmp(line, "scene_sensitivity")) {
            result.scene_sensitivity = bounded_int(equals, 1, 10, 5);
        } else if (!strcmp(line, "sensitivity")) {
            shared_sensitivity = bounded_int(equals, 1, 10, 5);
        } else if (!strcmp(line, "update_rate_hz")) {
            result.update_rate_hz = bounded_int(equals, 1, 10, 10);
        } else {
            for (int quadrant = 0; quadrant < 4; ++quadrant) {
                char key[40];
                snprintf(key, sizeof key, "sensitivity_q%d", quadrant + 1);
                if (!strcmp(line, key)) {
                    result.sensitivity[quadrant] = bounded_int(equals, 0, 10, 5);
                    quadrant_set[quadrant] = true;
                    break;
                }
                snprintf(key, sizeof key, "person_sensitivity_q%d", quadrant + 1);
                if (!strcmp(line, key)) {
                    result.person_sensitivity[quadrant] = bounded_int(equals, 0, 10, 5);
                    person_quadrant_set[quadrant] = true;
                    break;
                }
                snprintf(key, sizeof key, "terrain_redraw_sensitivity_q%d", quadrant + 1);
                if (!strcmp(line, key)) {
                    result.terrain_redraw_sensitivity[quadrant] = bounded_int(equals, 1, 10, 5);
                    terrain_redraw_set[quadrant] = true;
                    break;
                }
                snprintf(key, sizeof key, "terrain_minimum_light_q%d", quadrant + 1);
                if (!strcmp(line, key)) {
                    result.terrain_minimum_light[quadrant] = bounded_int(equals, 0, 255, 20);
                    terrain_light_set[quadrant] = true;
                    break;
                }
            }
        }
    }
    fclose(file);

    for (int quadrant = 0; quadrant < 4; ++quadrant) {
        if (!quadrant_set[quadrant]) result.sensitivity[quadrant] = shared_sensitivity;
        if (!person_quadrant_set[quadrant]) result.person_sensitivity[quadrant] = 5;
        if (!terrain_redraw_set[quadrant]) result.terrain_redraw_sensitivity[quadrant] = result.scene_sensitivity;
        if (!terrain_light_set[quadrant]) result.terrain_minimum_light[quadrant] = 20;
    }
    return result;
}

static bool save_settings(const Settings *next) {
    /* Write a temporary file and rename it so readers never see half-written controls. */
    const char *path = SETTINGS_PATH;
    char temporary[4096];
    if (snprintf(temporary, sizeof temporary, "%s.tmp", path) >= (int)sizeof temporary) return false;
    FILE *file = fopen(temporary, "w");
    if (!file) return false;

    bool ok = fprintf(file,
        "raw_bind_address=%s\n"
        "raw_port=%d\n"
        "overlay_bind_address=%s\n"
        "overlay_port=%d\n"
        "enabled=%s\n"
        "motion_overlay_enabled=%s\n"
        "segmentation_enabled=%s\n"
        "person_tracker_enabled=%s\n"
        "mqtt_enabled=%s\n"
        "person_distance_scale_px_m=%d\n"
        "scene_sensitivity=%d\n"
        "sensitivity_q1=%d\n"
        "sensitivity_q2=%d\n"
        "sensitivity_q3=%d\n"
        "sensitivity_q4=%d\n"
        "person_sensitivity_q1=%d\n"
        "person_sensitivity_q2=%d\n"
        "person_sensitivity_q3=%d\n"
        "person_sensitivity_q4=%d\n"
        "terrain_redraw_sensitivity_q1=%d\n"
        "terrain_redraw_sensitivity_q2=%d\n"
        "terrain_redraw_sensitivity_q3=%d\n"
        "terrain_redraw_sensitivity_q4=%d\n"
        "terrain_minimum_light_q1=%d\n"
        "terrain_minimum_light_q2=%d\n"
        "terrain_minimum_light_q3=%d\n"
        "terrain_minimum_light_q4=%d\n"
        "update_rate_hz=%d\n",
        next->raw_bind_address,
        next->raw_port,
        next->overlay_bind_address,
        next->overlay_port,
        next->tracker_enabled ? "on" : "off",
        next->contours_enabled ? "on" : "off",
        next->segmentation_enabled ? "on" : "off",
        next->person_tracker_enabled ? "on" : "off",
        next->mqtt_enabled ? "on" : "off",
        next->person_distance_scale_px_m,
        next->scene_sensitivity,
        next->sensitivity[0], next->sensitivity[1],
        next->sensitivity[2], next->sensitivity[3],
        next->person_sensitivity[0], next->person_sensitivity[1],
        next->person_sensitivity[2], next->person_sensitivity[3],
        next->terrain_redraw_sensitivity[0], next->terrain_redraw_sensitivity[1],
        next->terrain_redraw_sensitivity[2], next->terrain_redraw_sensitivity[3],
        next->terrain_minimum_light[0], next->terrain_minimum_light[1],
        next->terrain_minimum_light[2], next->terrain_minimum_light[3],
        next->update_rate_hz) >= 0;

    if (fflush(file) != 0) ok = false;
    if (ok && fsync(fileno(file)) != 0) ok = false;
    if (fclose(file) != 0) ok = false;
#ifdef _WIN32
    /* Match fopen/getenv's filename encoding; replace without deleting first. */
    if (ok && !windows_replace_file(temporary, path)) ok = false;
#else
    if (ok && rename(temporary, path) != 0) ok = false;
#endif
    if (!ok) unlink(temporary);
    return ok;
}

static Settings current_settings(void) {
    pthread_mutex_lock(&settings_mutex);
    Settings copy = settings;
    pthread_mutex_unlock(&settings_mutex);
    return copy;
}

static bool update_settings_locked(Settings next) {
    bool ok = save_settings(&next);
    if (ok) settings = next;
    if (!ok) log_message("could not save settings.conf");
    return ok;
}

static bool update_settings(Settings next) {
    pthread_mutex_lock(&settings_mutex);
    bool ok = update_settings_locked(next);
    pthread_mutex_unlock(&settings_mutex);
    return ok;
}

static int publish_text(const char *topic, const char *text, bool retain) {
    return mqtt_client_publish(&mqtt_client, topic, text, retain);
}

static void publish_current_states(void) {
    Settings current = current_settings();
    bool people_quadrants[4], motion_quadrants[4];
    for (int quadrant = 0; quadrant < 4; ++quadrant) {
        people_quadrants[quadrant] = atomic_load(&people_quadrant_detected[quadrant]);
        motion_quadrants[quadrant] = atomic_load(&motion_quadrant_detected[quadrant]);
    }
    publish_text(motion_mqtt.service_availability, "online", true);
    motion_mqtt_publish_controls(&motion_mqtt, &mqtt_client, current.tracker_enabled,
                                 current.sensitivity, current.update_rate_hz);
    terrain_mqtt_publish_controls(&terrain_mqtt, &mqtt_client, current.contours_enabled,
                                  current.segmentation_enabled, current.scene_sensitivity,
                                  current.terrain_redraw_sensitivity, current.terrain_minimum_light);
    motion_mqtt_publish_detection(&motion_mqtt, &mqtt_client,
                                  atomic_load(&motion_stream_active), atomic_load(&motion_detected),
                                  motion_quadrants);
    person_mqtt_publish_controls(&person_mqtt, &mqtt_client,
                                 current.person_tracker_enabled, current.person_sensitivity);
    person_mqtt_publish_detection(&person_mqtt, &mqtt_client,
                                  atomic_load(&people_status_active), atomic_load(&people_detected),
                                  people_quadrants);
}

static void publish_all_discovery(void) {
    motion_mqtt_publish_discovery(&motion_mqtt, &mqtt_client);
    terrain_mqtt_publish_discovery(&terrain_mqtt, &mqtt_client, motion_mqtt.service_availability);
    person_mqtt_publish_discovery(&person_mqtt, &mqtt_client, motion_mqtt.service_availability);
}

static void mqtt_on_connect(void *context, MqttClient *client) {
    (void)context;
    motion_mqtt_subscribe(&motion_mqtt, client);
    terrain_mqtt_subscribe(&terrain_mqtt, client);
    person_mqtt_subscribe(&person_mqtt, client);
    publish_all_discovery();
    publish_current_states();
    log_message("connected to the configured MQTT broker");
}

static void mqtt_on_disconnect(void *context, MqttClient *client) {
    (void)context;
    (void)client;
}
static void mqtt_on_message(void *context, const char *topic, const char *value) {
    (void)context;
    if (!topic || !value) return;
    Settings next = current_settings();
    PersonMqttCommand person_command = person_mqtt_parse_command(&person_mqtt, topic, value);
    if (person_command.type != PERSON_MQTT_NO_COMMAND) {
        if (person_command.type == PERSON_MQTT_SET_TRACKER)
            next.person_tracker_enabled = person_command.value != 0;
        else if (person_command.type == PERSON_MQTT_SET_SENSITIVITY)
            next.person_sensitivity[person_command.quadrant] = person_command.value;
        if (update_settings(next)) publish_current_states();
        return;
    }

    MotionMqttCommand motion_command = motion_mqtt_parse_command(&motion_mqtt, topic, value);
    if (motion_command.type != MOTION_MQTT_NO_COMMAND) {
        if (motion_command.type == MOTION_MQTT_SET_TRACKER)
            next.tracker_enabled = motion_command.value != 0;
        else if (motion_command.type == MOTION_MQTT_SET_RATE)
            next.update_rate_hz = motion_command.value;
        else if (motion_command.type == MOTION_MQTT_SET_SENSITIVITY)
            next.sensitivity[motion_command.quadrant] = motion_command.value;
        if (update_settings(next)) publish_current_states();
        return;
    }

    TerrainMqttCommand terrain_command = terrain_mqtt_parse_command(&terrain_mqtt, topic, value);
    if (terrain_command.type == TERRAIN_MQTT_NO_COMMAND) return;
    if (terrain_command.type == TERRAIN_MQTT_SET_CONTOURS)
        next.contours_enabled = terrain_command.value != 0;
    else if (terrain_command.type == TERRAIN_MQTT_SET_SEGMENTATION)
        next.segmentation_enabled = terrain_command.value != 0;
    else if (terrain_command.type == TERRAIN_MQTT_SET_REDRAW_SENSITIVITY)
        next.terrain_redraw_sensitivity[terrain_command.quadrant] = terrain_command.value;
    else if (terrain_command.type == TERRAIN_MQTT_SET_MINIMUM_LIGHT)
        next.terrain_minimum_light[terrain_command.quadrant] = terrain_command.value;
    if (update_settings(next)) publish_current_states();
}

#ifndef _WIN32
static bool control_state(json_object *out) {
    Settings current = current_settings();
    json_object_object_add(out, "motion_contours", json_object_new_boolean(current.contours_enabled));
    json_object_object_add(out, "terrain_overlay", json_object_new_boolean(current.segmentation_enabled));
    json_object_object_add(out, "person_overlay", json_object_new_boolean(current.person_tracker_enabled));
    return true;
}

static const char *control_identifier(json_object *value) {
    static const char *ids[] = {"motion_contours", "terrain_overlay", "person_overlay"};
    if (!value || !json_object_is_type(value, json_type_string)) return NULL;
    const char *name = json_object_get_string(value);
    size_t length = (size_t)json_object_get_string_len(value);
    for (size_t i = 0; i < sizeof ids / sizeof ids[0]; ++i)
        if (length == strlen(ids[i]) && !memcmp(name, ids[i], length)) return ids[i];
    return NULL;
}

static bool control_enabled(const char *id, json_object *value) {
    if (!id || !value || !json_object_is_type(value, json_type_boolean)) return false;
    pthread_mutex_lock(&settings_mutex);
    Settings next = settings;
    bool enabled = json_object_get_boolean(value);
    if (!strcmp(id, "motion_contours")) next.contours_enabled = enabled;
    else if (!strcmp(id, "terrain_overlay")) next.segmentation_enabled = enabled;
    else if (!strcmp(id, "person_overlay")) next.person_tracker_enabled = enabled;
    else { pthread_mutex_unlock(&settings_mutex); return false; }
    bool saved = update_settings_locked(next);
    pthread_mutex_unlock(&settings_mutex);
    if (!saved) return false;
    publish_current_states();
    return true;
}

static bool socket_write_all(int fd, const char *data, size_t size) {
    while (size) {
        ssize_t count = send(fd, data, size, MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        data += count; size -= (size_t)count;
    }
    return true;
}

static void *control_client(void *argument) {
    int fd = (int)(intptr_t)argument;
    char line[1024]; size_t used = 0; bool complete = false;
    struct pollfd ready = {.fd = fd, .events = POLLIN};
    const double deadline = monotonic_seconds() + 1.5;
    while (used < sizeof line - 1) {
        int remaining = (int)((deadline - monotonic_seconds()) * 1000);
        if (remaining <= 0) break;
        int result = poll(&ready, 1, remaining);
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) break;
        ssize_t count = recv(fd, line + used, sizeof line - 1 - used, 0);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        used += (size_t)count;
        char *newline = memchr(line, '\n', used);
        if (newline) { complete = newline == line + used - 1; used = (size_t)(newline - line); break; }
    }
    line[used] = 0;
    json_tokener *tokener = json_tokener_new();
    json_object *request = complete ? json_tokener_parse_ex(tokener, line, (int)used) : NULL;
    size_t parsed = json_tokener_get_parse_end(tokener);
    while (parsed < used && g_ascii_isspace(line[parsed])) ++parsed;
    json_object *op = NULL, *id = NULL, *enabled = NULL;
    json_object *response = json_object_new_object();
    bool valid = complete && json_tokener_get_error(tokener) == json_tokener_success && parsed == used && request && json_object_is_type(request, json_type_object) &&
        json_object_object_get_ex(request, "op", &op) && json_object_is_type(op, json_type_string);
    const char *operation = valid ? json_object_get_string(op) : "";
    size_t operation_length = valid ? (size_t)json_object_get_string_len(op) : 0;
    if (valid && operation_length == 3 && !memcmp(operation, "get", 3) && json_object_object_length(request) == 1) {
        json_object_object_add(response, "ok", json_object_new_boolean(true));
        control_state(response);
    } else if (valid && operation_length == 3 && !memcmp(operation, "set", 3) && json_object_object_length(request) == 3 &&
        json_object_object_get_ex(request, "id", &id) && control_identifier(id) &&
        json_object_object_get_ex(request, "enabled", &enabled) && control_enabled(control_identifier(id), enabled)) {
        json_object_object_add(response, "ok", json_object_new_boolean(true));
        control_state(response);
    } else {
        json_object_object_add(response, "ok", json_object_new_boolean(false));
        json_object_object_add(response, "error", json_object_new_string("Invalid control request or update failed"));
    }
    const char *encoded = json_object_to_json_string_ext(response, JSON_C_TO_STRING_PLAIN);
    char output[384];
    int length = snprintf(output, sizeof output, "%s\n", encoded);
    if (length > 0 && (size_t)length < sizeof output) socket_write_all(fd, output, (size_t)length);
    if (request) json_object_put(request);
    json_tokener_free(tokener);
    json_object_put(response);
    close(fd);
    return NULL;
}

static void *control_server(void *unused) {
    (void)unused;
    while (!stopping) {
        struct pollfd ready = {.fd = control_listener, .events = POLLIN};
        int result = poll(&ready, 1, 200);
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) continue;
        int client = accept(control_listener, NULL, NULL);
        if (client < 0) { if (errno == EINTR || errno == EAGAIN) continue; break; }
#ifdef SO_PEERCRED
        struct ucred peer; socklen_t peer_size = sizeof peer;
        if (getsockopt(client, SOL_SOCKET, SO_PEERCRED, &peer, &peer_size) != 0 || peer.uid != geteuid()) {
            close(client); continue;
        }
#endif
        control_client((void *)(intptr_t)client);
    }
    return NULL;
}

static bool start_control_server(pthread_t *thread) {
    struct stat existing;
    if (lstat(control_socket_path, &existing) == 0) {
        if (!S_ISSOCK(existing.st_mode) || existing.st_uid != geteuid()) return false;
        int check = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (check < 0) return false;
        struct sockaddr_un previous = {.sun_family = AF_UNIX};
        memcpy(previous.sun_path, control_socket_path, strlen(control_socket_path) + 1);
        bool active = connect(check, (struct sockaddr *)&previous, sizeof previous) == 0;
        int connect_error = errno;
        close(check);
        if (active || (connect_error != ECONNREFUSED && connect_error != ENOENT) || unlink(control_socket_path) != 0) return false;
    } else if (errno != ENOENT) return false;
    control_listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (control_listener < 0) return false;
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    if (strlen(control_socket_path) >= sizeof address.sun_path) { close(control_listener); control_listener = -1; return false; }
    memcpy(address.sun_path, control_socket_path, strlen(control_socket_path) + 1);
    if (bind(control_listener, (struct sockaddr *)&address, sizeof address) != 0) {
        close(control_listener); control_listener = -1; return false;
    }
    if (chmod(control_socket_path, 0600) != 0 || listen(control_listener, 4) != 0) {
        close(control_listener); control_listener = -1; unlink(control_socket_path); return false;
    }
    if (pthread_create(thread, NULL, control_server, NULL) != 0) {
        close(control_listener); control_listener = -1; unlink(control_socket_path); return false;
    }
    return true;
}
#endif

/* The compositor owns NanoDet; read its local status endpoint instead of running a second model. */
static bool read_people_quadrants(int counts[4], double *closest_m, double quadrant_m[4]) {
    if (!counts || !closest_m || !quadrant_m) return false;
    *closest_m = NAN;
    for (int quadrant = 0; quadrant < 4; ++quadrant) {
        counts[quadrant] = 0;
        quadrant_m[quadrant] = NAN;
    }
    Settings current = current_settings();
    GSocketClient *client = g_socket_client_new();
    g_socket_client_set_family(client, G_SOCKET_FAMILY_IPV4);
    g_socket_client_set_timeout(client, 2);
    GError *error = NULL;
    GSocketConnection *connection = g_socket_client_connect_to_host(
        client, "127.0.0.1", (guint16)current.overlay_port, NULL, &error);
    g_object_unref(client);
    if (!connection) { g_clear_error(&error); return false; }
    g_socket_set_timeout(g_socket_connection_get_socket(connection), 2);

    const char request[] = "GET /people-status HTTP/1.0\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    GOutputStream *output = g_io_stream_get_output_stream(G_IO_STREAM(connection));
    gsize written = 0;
    bool ok = g_output_stream_write_all(output, request, sizeof request - 1,
                                         &written, NULL, &error) && written == sizeof request - 1;
    GInputStream *input = g_io_stream_get_input_stream(G_IO_STREAM(connection));
    char response[2048];
    size_t used = 0;
    while (ok) {
        if (used >= sizeof response - 1) { ok = false; break; }
        gssize amount = g_input_stream_read(input, response + used,
                                             sizeof response - 1 - used, NULL, &error);
        if (amount < 0) { ok = false; break; }
        if (amount == 0) break;
        used += (size_t)amount;
    }
    g_io_stream_close(G_IO_STREAM(connection), NULL, NULL);
    g_object_unref(connection);
    if (!ok) { g_clear_error(&error); return false; }
    response[used] = '\0';
    char *body = strstr(response, "\r\n\r\n");
    if (!body) return false;
    json_object *payload = json_tokener_parse(body + 4);
    json_object *quadrants = NULL;
    json_object *distance = NULL, *quadrant_distance = NULL;
    bool valid = payload && json_object_object_get_ex(payload, "quadrants", &quadrants) &&
                 json_object_is_type(quadrants, json_type_array) &&
                 json_object_array_length(quadrants) == 4;
    if (valid && json_object_object_get_ex(payload, "distance_m", &distance) &&
        distance && json_object_get_type(distance) != json_type_null) {
        double value = json_object_get_double(distance);
        if (isfinite(value) && value > 0.0) *closest_m = value;
    }
    bool distances_valid = valid && json_object_object_get_ex(payload, "quadrant_distance_m", &quadrant_distance) &&
                           json_object_is_type(quadrant_distance, json_type_array) &&
                           json_object_array_length(quadrant_distance) == 4;
    for (int quadrant = 0; distances_valid && quadrant < 4; ++quadrant) {
        json_object *value = json_object_array_get_idx(quadrant_distance, (size_t)quadrant);
        if (!value || json_object_get_type(value) == json_type_null) continue;
        double meters = json_object_get_double(value);
        if (isfinite(meters) && meters > 0.0) quadrant_m[quadrant] = meters;
    }
    for (int quadrant = 0; valid && quadrant < 4; ++quadrant) {
        json_object *value = json_object_array_get_idx(quadrants, (size_t)quadrant);
        int count = value ? json_object_get_int(value) : -1;
        if (!value || count < 0 || count > 400) valid = false;
        else counts[quadrant] = count;
    }
    if (payload) json_object_put(payload);
    return valid;
}

static void *people_status_worker(void *unused) {
    (void)unused;
    bool available = false, state_known = false, quadrant_on[4] = {false, false, false, false};
    bool any_on = false;
    while (!stopping) {
        int counts[4] = {0, 0, 0, 0};
        double closest_m, quadrant_m[4];
        if (read_people_quadrants(counts, &closest_m, quadrant_m)) {
            bool changed = !available || !state_known;
            available = true;
            atomic_store(&people_status_active, true);
            bool next_any = false;
            bool next_quadrants[4];
            for (int quadrant = 0; quadrant < 4; ++quadrant) {
                bool next = counts[quadrant] > 0;
                if (next != quadrant_on[quadrant]) changed = true;
                quadrant_on[quadrant] = next;
                next_quadrants[quadrant] = next;
                atomic_store(&people_quadrant_detected[quadrant], next);
                next_any |= next;
            }
            if (next_any != any_on) changed = true;
            any_on = next_any;
            atomic_store(&people_detected, any_on);
            if (changed)
                person_mqtt_publish_detection(&person_mqtt, &mqtt_client, true, any_on, next_quadrants);
            person_mqtt_publish_distances(&person_mqtt, &mqtt_client, closest_m, quadrant_m);
            state_known = true;
            sleep_milliseconds(500);
        } else {
            bool changed = available || !state_known || any_on;
            available = false;
            atomic_store(&people_status_active, false);
            any_on = false;
            atomic_store(&people_detected, false);
            for (int quadrant = 0; quadrant < 4; ++quadrant) {
                if (quadrant_on[quadrant]) changed = true;
                quadrant_on[quadrant] = false;
                atomic_store(&people_quadrant_detected[quadrant], false);
            }
            if (changed) {
                const bool no_quadrants[4] = {false, false, false, false};
                person_mqtt_publish_detection(&person_mqtt, &mqtt_client, false, false, no_quadrants);
            }
            const double no_distances[4] = {NAN, NAN, NAN, NAN};
            person_mqtt_publish_distances(&person_mqtt, &mqtt_client, NAN, no_distances);
            state_known = true;
            sleep_milliseconds(1000);
        }
    }
    const bool no_quadrants[4] = {false, false, false, false};
    person_mqtt_publish_detection(&person_mqtt, &mqtt_client, false, false, no_quadrants);
    const double no_distances[4] = {NAN, NAN, NAN, NAN};
    person_mqtt_publish_distances(&person_mqtt, &mqtt_client, NAN, no_distances);
    atomic_store(&people_status_active, false);
    atomic_store(&people_detected, false);
    return NULL;
}

static void *motion_worker(void *unused) {
    /* Read untouched MJPEG frames from 8090; split and analyze each camera independently. */
    (void)unused;
    VideoMotion detector = {0};
    bool state_known = false, motion_on = false, available = false;
    bool quadrant_on[4] = {false, false, false, false};
    double last_motion[4] = {0}, last_sample = 0.0;

    while (!stopping) {
        Settings current = current_settings();
        if (!current.tracker_enabled) {
            if (available) motion_mqtt_publish_availability(&motion_mqtt, &mqtt_client, false);
            if (!state_known || motion_on) motion_mqtt_publish_state(&motion_mqtt, &mqtt_client, false);
            for (int quadrant = 0; quadrant < 4; ++quadrant) {
                if (quadrant_on[quadrant]) motion_mqtt_publish_quadrant(&motion_mqtt, &mqtt_client, quadrant, false);
                quadrant_on[quadrant] = false;
                atomic_store(&motion_quadrant_detected[quadrant], false);
            }
            available = false;
            state_known = true;
            motion_on = false;
            atomic_store(&motion_stream_active, false);
            atomic_store(&motion_detected, false);
            memset(last_motion, 0, sizeof last_motion);
            last_sample = 0.0;
            memset(&detector, 0, sizeof detector);
            sleep_milliseconds(200);
            continue;
        }

        VideoInput *stream = video_input_open_raw();
        if (!stream) {
            if (available) motion_mqtt_publish_availability(&motion_mqtt, &mqtt_client, false);
            if (!state_known || motion_on) motion_mqtt_publish_state(&motion_mqtt, &mqtt_client, false);
            for (int quadrant = 0; quadrant < 4; ++quadrant) {
                if (quadrant_on[quadrant]) motion_mqtt_publish_quadrant(&motion_mqtt, &mqtt_client, quadrant, false);
                quadrant_on[quadrant] = false;
                atomic_store(&motion_quadrant_detected[quadrant], false);
            }
            available = false;
            state_known = true;
            motion_on = false;
            atomic_store(&motion_stream_active, false);
            atomic_store(&motion_detected, false);
            memset(last_motion, 0, sizeof last_motion);
            memset(&detector, 0, sizeof detector);
            sleep_milliseconds(1000);
            continue;
        }

        available = true;
        state_known = true;
        motion_on = false;
        atomic_store(&motion_stream_active, true);
        atomic_store(&motion_detected, false);
        memset(last_motion, 0, sizeof last_motion);
        last_sample = 0.0;
        motion_mqtt_publish_availability(&motion_mqtt, &mqtt_client, true);
        motion_mqtt_publish_state(&motion_mqtt, &mqtt_client, false);
        for (int quadrant = 0; quadrant < 4; ++quadrant) {
            quadrant_on[quadrant] = false;
            atomic_store(&motion_quadrant_detected[quadrant], false);
            motion_mqtt_publish_quadrant(&motion_mqtt, &mqtt_client, quadrant, false);
        }

        while (!stopping && current_settings().tracker_enabled) {
            unsigned char *jpeg = NULL;
            size_t length = 0;
            if (video_input_read_jpeg(stream, &jpeg, &length) != 0) break;

            current = current_settings();
            double now = monotonic_seconds();
            double interval = 1.0 / current.update_rate_hz;
            if (now - last_sample >= interval) {
                int detected[4] = {0};
                if (video_motion_jpeg(&detector, jpeg, length, current.sensitivity, detected) == 0) {
                    bool any_motion = false;
                    for (int quadrant = 0; quadrant < 4; ++quadrant) {
                        if (current.sensitivity[quadrant] == 0) last_motion[quadrant] = 0.0;
                        else if (detected[quadrant]) last_motion[quadrant] = now;
                        bool next = last_motion[quadrant] > 0.0 && now - last_motion[quadrant] < 1.0;
                        if (next != quadrant_on[quadrant]) {
                            quadrant_on[quadrant] = next;
                            atomic_store(&motion_quadrant_detected[quadrant], next);
                            motion_mqtt_publish_quadrant(&motion_mqtt, &mqtt_client, quadrant, next);
                        }
                        any_motion |= next;
                    }
                    if (any_motion != motion_on) {
                        motion_on = any_motion;
                        atomic_store(&motion_detected, any_motion);
                        motion_mqtt_publish_state(&motion_mqtt, &mqtt_client, any_motion);
                    }
                }
                last_sample = now;
            }
            free(jpeg);
        }

        video_input_close(stream);
        if (available) motion_mqtt_publish_availability(&motion_mqtt, &mqtt_client, false);
        if (motion_on) motion_mqtt_publish_state(&motion_mqtt, &mqtt_client, false);
        for (int quadrant = 0; quadrant < 4; ++quadrant) {
            if (quadrant_on[quadrant]) motion_mqtt_publish_quadrant(&motion_mqtt, &mqtt_client, quadrant, false);
            quadrant_on[quadrant] = false;
            atomic_store(&motion_quadrant_detected[quadrant], false);
        }
        available = false;
        motion_on = false;
        atomic_store(&motion_stream_active, false);
        atomic_store(&motion_detected, false);
        state_known = true;
        memset(&detector, 0, sizeof detector);
        if (!stopping) sleep_milliseconds(500);
    }
    return NULL;
}

static void handle_signal(int signal_number) {
    (void)signal_number;
    stopping = 1;
}

int main(void) {
    signal(SIGTERM, handle_signal);
    signal(SIGINT, handle_signal);
    settings = load_settings();
    if (settings.mqtt_enabled &&
        (!motion_mqtt_load(&motion_mqtt, TOPICS_PATH) || !terrain_mqtt_load(&terrain_mqtt, TOPICS_PATH))) {
        log_message("could not load required MQTT topic names from topics.conf");
        return 1;
    }
    if (settings.mqtt_enabled && !person_mqtt_load(&person_mqtt,
            runtime_path("VIDEO_COMPOSER_PEOPLE_MQTT_CONFIG", "people-mqtt.conf"))) {
        log_message("could not load people MQTT settings");
        return 1;
    }
    if (!save_settings(&settings)) {
        log_message("could not initialize settings.conf");
        return 1;
    }

    const MqttCallbacks callbacks = {
        .context = NULL,
        .on_connect = mqtt_on_connect,
        .on_disconnect = mqtt_on_disconnect,
        .on_message = mqtt_on_message,
    };
    if (!mqtt_client_start(&mqtt_client, settings.mqtt_enabled,
                           motion_mqtt.service_availability, &callbacks)) {
        log_message("could not start MQTT client");
        return 1;
    }
    if (!settings.mqtt_enabled) log_message("MQTT disabled by settings.conf");

    pthread_t motion_thread, people_thread;
#ifndef _WIN32
    pthread_t control_thread;
    bool control_started = start_control_server(&control_thread);
    if (!control_started) log_message("local overlay control socket unavailable");
#endif
    bool motion_started = pthread_create(&motion_thread, NULL, motion_worker, NULL) == 0;
    bool people_started = motion_started && pthread_create(&people_thread, NULL, people_status_worker, NULL) == 0;
    if (!motion_started || !people_started) {
        log_message("could not start detection workers");
        stopping = 1;
    }
    while (!stopping) sleep_milliseconds(200);
    if (motion_started) pthread_join(motion_thread, NULL);
    if (people_started) pthread_join(people_thread, NULL);
#ifndef _WIN32
    if (control_started) {
        pthread_join(control_thread, NULL);
        close(control_listener); control_listener = -1;
        unlink(control_socket_path);
    }
#endif

    motion_mqtt_publish_availability(&motion_mqtt, &mqtt_client, false);
    motion_mqtt_publish_state(&motion_mqtt, &mqtt_client, false);
    const bool no_quadrants[4] = {false, false, false, false};
    const double no_distances[4] = {NAN, NAN, NAN, NAN};
    person_mqtt_publish_detection(&person_mqtt, &mqtt_client, false, false, no_quadrants);
    person_mqtt_publish_distances(&person_mqtt, &mqtt_client, NAN, no_distances);
    for (int quadrant = 0; quadrant < 4; ++quadrant) {
        motion_mqtt_publish_quadrant(&motion_mqtt, &mqtt_client, quadrant, false);
    }
    publish_text(motion_mqtt.service_availability, "offline", true);
    mqtt_client_stop(&mqtt_client);
    return 0;
}
