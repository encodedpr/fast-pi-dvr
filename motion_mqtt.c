#define _POSIX_C_SOURCE 200809L
#include "motion_mqtt.h"

#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool copy_value(char *destination, size_t capacity, const char *value) {
    size_t length = strlen(value);
    if (!length || length >= capacity) return false;
    memcpy(destination, value, length + 1);
    return true;
}

static bool has_value(const char *value) {
    return value && value[0] != '\0';
}

bool motion_mqtt_load(MotionMqtt *settings, const char *topics_path) {
    if (!settings || !topics_path || !*topics_path) return false;
    memset(settings, 0, sizeof *settings);
    FILE *file = fopen(topics_path, "r");
    if (!file) return false;
    char line[320];
    bool ok = true;
    while (fgets(line, sizeof line, file)) {
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
        char *equals = strchr(line, '=');
        if (!equals) continue;
        *equals++ = '\0';
        equals[strcspn(equals, "\r\n")] = '\0';
#define FIELD(key, member) if (!strcmp(line, key)) { ok = copy_value(settings->member, sizeof settings->member, equals); }
        FIELD("service_availability", service_availability)
        FIELD("motion_availability", availability)
        FIELD("motion_state", state)
        FIELD("tracker_state", tracker_state)
        FIELD("tracker_command", tracker_command)
        FIELD("rate_state", rate_state)
        FIELD("rate_command", rate_command)
        FIELD("discovery_sensor", discovery_sensor)
        FIELD("discovery_tracker", discovery_tracker)
        FIELD("discovery_rate", discovery_rate)
        FIELD("discovery_legacy_sensitivity", discovery_legacy_sensitivity)
#undef FIELD
        for (int q = 0; q < MOTION_MQTT_QUADRANTS; ++q) {
            char key[48];
#define QUAD_FIELD(format, member) do { \
                snprintf(key, sizeof key, format, q + 1); \
                if (!strcmp(line, key)) ok = copy_value(settings->member[q], sizeof settings->member[q], equals); \
            } while (0)
            QUAD_FIELD("motion_q%d_state", quadrant_state);
            QUAD_FIELD("sensitivity_q%d_state", sensitivity_state);
            QUAD_FIELD("sensitivity_q%d_command", sensitivity_command);
            QUAD_FIELD("discovery_motion_q%d", discovery_quadrant);
            QUAD_FIELD("discovery_sensitivity_q%d", discovery_sensitivity);
#undef QUAD_FIELD
        }
        if (!ok) break;
    }
    if (ferror(file)) ok = false;
    fclose(file);
    if (!ok) return false;

    if (!has_value(settings->service_availability) || !has_value(settings->availability) ||
        !has_value(settings->state) || !has_value(settings->tracker_state) ||
        !has_value(settings->tracker_command) || !has_value(settings->rate_state) ||
        !has_value(settings->rate_command) || !has_value(settings->discovery_sensor) ||
        !has_value(settings->discovery_tracker) || !has_value(settings->discovery_rate) ||
        !has_value(settings->discovery_legacy_sensitivity)) return false;
    for (int q = 0; q < MOTION_MQTT_QUADRANTS; ++q) {
        if (!has_value(settings->quadrant_state[q]) || !has_value(settings->sensitivity_state[q]) ||
            !has_value(settings->sensitivity_command[q]) || !has_value(settings->discovery_quadrant[q]) ||
            !has_value(settings->discovery_sensitivity[q])) return false;
    }
    return true;
}

static void publish(MqttClient *client, const char *topic, const char *payload, bool retain) {
    mqtt_client_publish(client, topic, payload, retain);
}

static void discovery(MqttClient *client, const char *topic, json_object *payload) {
    publish(client, topic, json_object_to_json_string_ext(payload, JSON_C_TO_STRING_PLAIN), true);
    json_object_put(payload);
}

static json_object *device(void) {
    json_object *result = json_object_new_object();
    json_object *identifiers = json_object_new_array();
    json_object_array_add(identifiers, json_object_new_string("motion_tracker"));
    json_object_object_add(result, "identifiers", identifiers);
    json_object_object_add(result, "name", json_object_new_string("Motion Tracker"));
    json_object_object_add(result, "manufacturer", json_object_new_string("Video Pipeline"));
    json_object_object_add(result, "model", json_object_new_string("Four-quadrant pixel motion detector"));
    return result;
}

static json_object *switch_config(const MotionMqtt *settings, const char *name,
                                  const char *unique_id, const char *entity_id) {
    json_object *config = json_object_new_object();
    json_object_object_add(config, "name", json_object_new_string(name));
    json_object_object_add(config, "unique_id", json_object_new_string(unique_id));
    json_object_object_add(config, "default_entity_id", json_object_new_string(entity_id));
    json_object_object_add(config, "command_topic", json_object_new_string(settings->tracker_command));
    json_object_object_add(config, "state_topic", json_object_new_string(settings->tracker_state));
    json_object_object_add(config, "payload_on", json_object_new_string("ON"));
    json_object_object_add(config, "payload_off", json_object_new_string("OFF"));
    json_object_object_add(config, "state_on", json_object_new_string("ON"));
    json_object_object_add(config, "state_off", json_object_new_string("OFF"));
    json_object_object_add(config, "availability_topic", json_object_new_string(settings->service_availability));
    json_object_object_add(config, "device", device());
    return config;
}

static json_object *binary_sensor(const MotionMqtt *settings, const char *name,
                                  const char *unique_id, const char *entity_id,
                                  const char *state_topic) {
    json_object *config = json_object_new_object();
    json_object_object_add(config, "name", json_object_new_string(name));
    json_object_object_add(config, "unique_id", json_object_new_string(unique_id));
    json_object_object_add(config, "default_entity_id", json_object_new_string(entity_id));
    json_object_object_add(config, "device_class", json_object_new_string("motion"));
    json_object_object_add(config, "state_topic", json_object_new_string(state_topic));
    json_object_object_add(config, "payload_on", json_object_new_string("ON"));
    json_object_object_add(config, "payload_off", json_object_new_string("OFF"));
    json_object *availability = json_object_new_array();
    const char *topics[] = {settings->service_availability, settings->availability};
    for (int i = 0; i < 2; ++i) {
        json_object *entry = json_object_new_object();
        json_object_object_add(entry, "topic", json_object_new_string(topics[i]));
        json_object_array_add(availability, entry);
    }
    json_object_object_add(config, "availability", availability);
    json_object_object_add(config, "availability_mode", json_object_new_string("all"));
    json_object_object_add(config, "device", device());
    return config;
}

static void number(MqttClient *client, const char *topic, const char *name,
                   const char *unique_id, const char *entity_id,
                   const char *command, const char *state, int minimum, int maximum,
                   const char *unit) {
    json_object *config = json_object_new_object();
    json_object_object_add(config, "name", json_object_new_string(name));
    json_object_object_add(config, "unique_id", json_object_new_string(unique_id));
    json_object_object_add(config, "default_entity_id", json_object_new_string(entity_id));
    json_object_object_add(config, "command_topic", json_object_new_string(command));
    json_object_object_add(config, "state_topic", json_object_new_string(state));
    json_object_object_add(config, "min", json_object_new_int(minimum));
    json_object_object_add(config, "max", json_object_new_int(maximum));
    json_object_object_add(config, "step", json_object_new_int(1));
    json_object_object_add(config, "mode", json_object_new_string("slider"));
    if (unit) json_object_object_add(config, "unit_of_measurement", json_object_new_string(unit));
    json_object_object_add(config, "device", device());
    discovery(client, topic, config);
}

void motion_mqtt_subscribe(const MotionMqtt *settings, MqttClient *client) {
    if (!settings || !client) return;
    mqtt_client_subscribe(client, settings->tracker_command);
    mqtt_client_subscribe(client, settings->rate_command);
    for (int q = 0; q < MOTION_MQTT_QUADRANTS; ++q)
        mqtt_client_subscribe(client, settings->sensitivity_command[q]);
}

void motion_mqtt_publish_discovery(const MotionMqtt *settings, MqttClient *client) {
    if (!settings || !client) return;
    discovery(client, settings->discovery_sensor,
        binary_sensor(settings, "Motion", "encodedpi_motion_tracker",
                      "binary_sensor.encodedpi_motion", settings->state));
    discovery(client, settings->discovery_tracker,
        switch_config(settings, "Motion Tracker", "encodedpi_motion_tracker_switch",
                      "switch.encodedpi_motion_tracker"));
    for (int q = 0; q < MOTION_MQTT_QUADRANTS; ++q) {
        char name[64], unique_id[96], entity_id[112];
        snprintf(name, sizeof name, "Motion Quadrant %d", q + 1);
        snprintf(unique_id, sizeof unique_id, "encodedpi_motion_tracker_q%d", q + 1);
        snprintf(entity_id, sizeof entity_id, "binary_sensor.encodedpi_motion_q%d", q + 1);
        discovery(client, settings->discovery_quadrant[q],
            binary_sensor(settings, name, unique_id, entity_id, settings->quadrant_state[q]));

        snprintf(name, sizeof name, "Motion Sensitivity Quadrant %d", q + 1);
        snprintf(unique_id, sizeof unique_id, "encodedpi_motion_tracker_sensitivity_q%d", q + 1);
        snprintf(entity_id, sizeof entity_id, "number.encodedpi_motion_sensitivity_q%d", q + 1);
        number(client, settings->discovery_sensitivity[q], name, unique_id, entity_id,
               settings->sensitivity_command[q], settings->sensitivity_state[q], 0, 10, NULL);
    }
    number(client, settings->discovery_rate, "Motion Update Rate",
           "encodedpi_motion_tracker_update_rate", "number.encodedpi_motion_update_rate",
           settings->rate_command, settings->rate_state, 1, 10, "Hz");
    publish(client, settings->discovery_legacy_sensitivity, "", true);
}

MotionMqttCommand motion_mqtt_parse_command(const MotionMqtt *settings,
                                             const char *topic, const char *payload) {
    MotionMqttCommand result = {MOTION_MQTT_NO_COMMAND, -1, 0};
    if (!settings || !topic || !payload) return result;
    if (!strcmp(topic, settings->tracker_command)) {
        if (!strcmp(payload, "ON")) return (MotionMqttCommand){MOTION_MQTT_SET_TRACKER, -1, 1};
        if (!strcmp(payload, "OFF")) return (MotionMqttCommand){MOTION_MQTT_SET_TRACKER, -1, 0};
        return result;
    }
    int quadrant = -1;
    for (int q = 0; q < MOTION_MQTT_QUADRANTS; ++q)
        if (!strcmp(topic, settings->sensitivity_command[q])) quadrant = q;
    bool update_rate = !strcmp(topic, settings->rate_command);
    if (!update_rate && quadrant < 0) return result;
    char *end = NULL;
    long value = strtol(payload, &end, 10);
    if (end == payload || *end || value < (update_rate ? 1 : 0) || value > 10) return result;
    return (MotionMqttCommand){update_rate ? MOTION_MQTT_SET_RATE : MOTION_MQTT_SET_SENSITIVITY,
                               quadrant, (int)value};
}

void motion_mqtt_publish_controls(const MotionMqtt *settings, MqttClient *client,
                                  bool tracker_enabled, const int sensitivity[MOTION_MQTT_QUADRANTS],
                                  int update_rate_hz) {
    if (!settings || !client) return;
    publish(client, settings->tracker_state, tracker_enabled ? "ON" : "OFF", true);
    char value[16];
    snprintf(value, sizeof value, "%d", update_rate_hz);
    publish(client, settings->rate_state, value, true);
    if (!sensitivity) return;
    for (int q = 0; q < MOTION_MQTT_QUADRANTS; ++q) {
        snprintf(value, sizeof value, "%d", sensitivity[q]);
        publish(client, settings->sensitivity_state[q], value, true);
    }
}

void motion_mqtt_publish_detection(const MotionMqtt *settings, MqttClient *client,
                                   bool available, bool detected,
                                   const bool quadrant_detected[MOTION_MQTT_QUADRANTS]) {
    if (!settings || !client) return;
    publish(client, settings->availability, available ? "online" : "offline", true);
    publish(client, settings->state, detected ? "ON" : "OFF", true);
    if (!quadrant_detected) return;
    for (int q = 0; q < MOTION_MQTT_QUADRANTS; ++q)
        publish(client, settings->quadrant_state[q], quadrant_detected[q] ? "ON" : "OFF", true);
}

void motion_mqtt_publish_availability(const MotionMqtt *settings, MqttClient *client, bool available) {
    if (settings && client) publish(client, settings->availability, available ? "online" : "offline", true);
}

void motion_mqtt_publish_state(const MotionMqtt *settings, MqttClient *client, bool detected) {
    if (settings && client) publish(client, settings->state, detected ? "ON" : "OFF", true);
}

void motion_mqtt_publish_quadrant(const MotionMqtt *settings, MqttClient *client,
                                  int quadrant, bool detected) {
    if (settings && client && quadrant >= 0 && quadrant < MOTION_MQTT_QUADRANTS)
        publish(client, settings->quadrant_state[quadrant], detected ? "ON" : "OFF", true);
}
