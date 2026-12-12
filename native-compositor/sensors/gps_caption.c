#define _POSIX_C_SOURCE 200809L
#include "gps_caption.h"
#include "integrations/mqtt/mqtt.h"
#include <gio/gio.h>
#include <json-c/json.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static GMutex fix_lock;
static GpsCaptionFix current_fix;
static atomic_bool enabled;
static atomic_uint generation;
static MqttClient mqtt;
static char *flag_path;
static const char *availability = "encodedpi/video/gps_caption/availability";
static const char *state_topic = "encodedpi/video/gps_caption/state";
static const char *command_topic = "encodedpi/video/gps_caption/set";

static double monotonic(void) { return g_get_monotonic_time() / 1e6; }
static double wall_time(void) { return g_get_real_time() / 1e6; }

static bool number(json_object *root, const char *key, double *out) {
    json_object *value;
    if (!json_object_object_get_ex(root, key, &value) ||
        (!json_object_is_type(value, json_type_double) &&
         !json_object_is_type(value, json_type_int))) return false;
    *out = json_object_get_double(value);
    return isfinite(*out);
}

bool gps_caption_parse(const char *line, double wall_now, double mono_now, GpsCaptionFix *fix) {
    json_tokener *parser = json_tokener_new();
    json_object *root = json_tokener_parse_ex(parser, line, (int)strlen(line)), *value;
    size_t end = json_tokener_get_parse_end(parser);
    while (g_ascii_isspace(line[end])) end++;
    bool complete = json_tokener_get_error(parser) == json_tokener_success && !line[end];
    json_tokener_free(parser);
    if (!complete || !root || !json_object_is_type(root, json_type_object)) {
        if (root) json_object_put(root);
        fix->valid = false; return false;
    }
    bool tpv = json_object_object_get_ex(root, "class", &value) &&
        json_object_is_type(value, json_type_string) &&
        !strcmp(json_object_get_string(value), "TPV");
    if (tpv) {
        GpsCaptionFix next = {0};
        double mode;
        GDateTime *time = NULL;
        if (json_object_object_get_ex(root, "time", &value) &&
            json_object_is_type(value, json_type_string))
            time = g_date_time_new_from_iso8601(json_object_get_string(value), NULL);
        if (time) {
            next.report_time = g_date_time_to_unix(time) + g_date_time_get_microsecond(time) / 1e6;
            g_date_time_unref(time);
            next.received = mono_now;
            double age = wall_now - next.report_time;
            next.valid = number(root, "mode", &mode) && (mode == 2 || mode == 3) &&
                number(root, "lat", &next.lat) && fabs(next.lat) <= 90 &&
                number(root, "lon", &next.lon) && fabs(next.lon) <= 180 &&
                isfinite(wall_now) && isfinite(mono_now) && age >= -2 && age <= 10;
        }
        *fix = next;
    }
    json_object_put(root);
    return tpv;
}

void gps_caption_format(const GpsCaptionFix *fix, bool on, double wall_now,
                        double mono_now, char *out, size_t size) {
    if (!on) { g_strlcpy(out, "", size); return; }
    double age = wall_now - fix->report_time, elapsed = mono_now - fix->received;
    if (!fix->valid || !isfinite(fix->lat) || fabs(fix->lat) > 90 ||
        !isfinite(fix->lon) || fabs(fix->lon) > 180 ||
        !isfinite(age) || !isfinite(elapsed) || age < -2 || age > 10 ||
        elapsed < 0 || elapsed > 10) {
        g_strlcpy(out, "GPS unavailable", size);
        return;
    }
    char lat[G_ASCII_DTOSTR_BUF_SIZE], lon[G_ASCII_DTOSTR_BUF_SIZE];
    g_ascii_formatd(lat, sizeof lat, "%.5f", fix->lat);
    g_ascii_formatd(lon, sizeof lon, "%.5f", fix->lon);
    g_snprintf(out, size, "GPS %s, %s", lat, lon);
}

void gps_caption_text(char *out, size_t size) {
    g_mutex_lock(&fix_lock);
    GpsCaptionFix fix = current_fix;
    bool on = atomic_load(&enabled);
    g_mutex_unlock(&fix_lock);
    gps_caption_format(&fix, on, wall_time(), monotonic(), out, size);
}

static void invalidate(void) {
    g_mutex_lock(&fix_lock);
    current_fix.valid = false;
    g_mutex_unlock(&fix_lock);
}

static gpointer gps_worker(gpointer unused) {
    (void)unused;
    unsigned retry = 1;
    for (;;) {
        if (!atomic_load(&enabled)) { g_usleep(G_USEC_PER_SEC); continue; }
        unsigned epoch = atomic_load(&generation);
        GSocketClient *client = g_socket_client_new();
        g_socket_client_set_timeout(client, 3);
        GSocketConnection *connection = g_socket_client_connect_to_host(client, "192.168.2.1", 2947, NULL, NULL);
        g_object_unref(client);
        if (connection) {
            GSocket *socket = g_socket_connection_get_socket(connection);
            g_socket_set_timeout(socket, 1);
            const char watch[] = "?WATCH={\"enable\":true,\"json\":true};\n";
            gsize sent;
            GOutputStream *output = g_io_stream_get_output_stream(G_IO_STREAM(connection));
            bool watching = g_output_stream_write_all(output, watch, sizeof watch - 1, &sent, NULL, NULL);
            char buffer[8192];
            size_t used = 0;
            double tpv_at = monotonic();
            while (watching && atomic_load(&enabled) && epoch == atomic_load(&generation) &&
                   monotonic() - tpv_at <= 10) {
                GError *error = NULL;
                gssize n = g_socket_receive(socket, buffer + used, sizeof buffer - 1 - used, NULL, &error);
                if (n < 0 && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT)) {
                    g_clear_error(&error); continue;
                }
                g_clear_error(&error);
                if (n <= 0) break;
                used += (size_t)n;
                buffer[used] = 0;
                char *line = buffer, *end;
                while ((end = strchr(line, '\n'))) {
                    *end = 0;
                    g_mutex_lock(&fix_lock);
                    bool tpv = false;
                    if (atomic_load(&enabled) && epoch == atomic_load(&generation))
                        tpv = gps_caption_parse(line, wall_time(), monotonic(), &current_fix);
                    g_mutex_unlock(&fix_lock);
                    if (tpv) { tpv_at = monotonic(); retry = 1; }
                    line = end + 1;
                }
                used -= (size_t)(line - buffer);
                memmove(buffer, line, used);
                if (used == sizeof buffer - 1) break;
            }
            g_io_stream_close(G_IO_STREAM(connection), NULL, NULL);
            g_object_unref(connection);
        }
        invalidate();
        for (unsigned i = 0; i < retry && atomic_load(&enabled); i++) g_usleep(G_USEC_PER_SEC);
        retry = MIN(retry * 2, 30u);
    }
    return NULL;
}

static void publish_state(void) {
    mqtt_client_publish(&mqtt, state_topic, atomic_load(&enabled) ? "ON" : "OFF", true);
}

static void discover(void) {
    const char config[] = "{\"name\":\"GPS Caption\",\"unique_id\":\"encodedpi_gps_caption\","
        "\"default_entity_id\":\"switch.encodedpi_gps_caption\",\"icon\":\"mdi:map-marker\","
        "\"command_topic\":\"encodedpi/video/gps_caption/set\",\"state_topic\":\"encodedpi/video/gps_caption/state\","
        "\"availability_topic\":\"encodedpi/video/gps_caption/availability\","
        "\"device\":{\"identifiers\":[\"motion_tracker\"],\"name\":\"Motion Tracker\"}}";
    mqtt_client_publish(&mqtt, "homeassistant/switch/encodedpi_gps_caption/config", config, true);
    publish_state();
    mqtt_client_publish(&mqtt, availability, "online", true);
}

static void connected(void *context, MqttClient *client) {
    (void)context;
    mqtt_client_subscribe(client, command_topic);
    mqtt_client_subscribe(client, "homeassistant/status");
    discover();
}

static void message(void *context, const char *topic, const char *payload) {
    (void)context;
    if (!strcmp(topic, "homeassistant/status")) {
        if (!strcmp(payload, "ONLINE")) discover();
        return;
    }
    if (strcmp(topic, command_topic) || (strcmp(payload, "ON") && strcmp(payload, "OFF"))) return;
    bool on = !strcmp(payload, "ON");
    if (!g_file_set_contents(flag_path, on ? "ON\n" : "OFF\n", -1, NULL)) {
        g_warning("GPS caption setting could not be saved");
        publish_state(); return;
    }
    g_mutex_lock(&fix_lock);
    atomic_fetch_add(&generation, 1);
    current_fix.valid = false;
    atomic_store(&enabled, on);
    g_mutex_unlock(&fix_lock);
    publish_state();
}

void gps_caption_start(bool mqtt_enabled) {
    const char *settings = getenv("VIDEO_COMPOSER_SETTINGS");
    char *directory = g_path_get_dirname(settings && *settings ? settings : "settings.conf");
    flag_path = g_build_filename(directory, "gps-caption-enabled", NULL);
    g_free(directory);
    char *saved = NULL;
    g_file_get_contents(flag_path, &saved, NULL, NULL);
    atomic_init(&enabled, saved && !strcmp(saved, "ON\n"));
    atomic_init(&generation, 0);
    g_free(saved);
    g_setenv("VIDEO_COMPOSER_MQTT_CLIENT_ID", "encodedpi-gps-caption", TRUE);
    MqttCallbacks callbacks = {.on_connect = connected, .on_message = message};
    if (!mqtt_client_start(&mqtt, mqtt_enabled, availability, &callbacks))
        g_warning("GPS caption MQTT control unavailable");
    g_thread_unref(g_thread_new("gps-caption", gps_worker, NULL));
}
