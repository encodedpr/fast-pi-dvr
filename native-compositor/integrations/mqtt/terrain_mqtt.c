#define _POSIX_C_SOURCE 200809L
#include "terrain_mqtt.h"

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

bool terrain_mqtt_load(TerrainMqtt *settings, const char *topics_path) {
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
        FIELD("contours_state", contours_state)
        FIELD("contours_command", contours_command)
        FIELD("segmentation_state", segmentation_state)
        FIELD("segmentation_command", segmentation_command)
        FIELD("scene_sensitivity_state", scene_sensitivity_state)
        FIELD("scene_sensitivity_command", scene_sensitivity_command)
        FIELD("discovery_contours", discovery_contours)
        FIELD("discovery_segmentation", discovery_segmentation)
        FIELD("discovery_scene_sensitivity", discovery_scene_sensitivity)
#undef FIELD
        for (int q = 0; q < TERRAIN_MQTT_QUADRANTS; ++q) {
            char key[64];
#define QUAD_FIELD(format, member) do { \
                snprintf(key, sizeof key, format, q + 1); \
                if (!strcmp(line, key)) ok = copy_value(settings->member[q], sizeof settings->member[q], equals); \
            } while (0)
            QUAD_FIELD("terrain_redraw_sensitivity_q%d_state", redraw_state);
            QUAD_FIELD("terrain_redraw_sensitivity_q%d_command", redraw_command);
            QUAD_FIELD("terrain_minimum_light_q%d_state", minimum_light_state);
            QUAD_FIELD("terrain_minimum_light_q%d_command", minimum_light_command);
            QUAD_FIELD("discovery_terrain_redraw_q%d", discovery_redraw);
            QUAD_FIELD("discovery_terrain_light_q%d", discovery_minimum_light);
#undef QUAD_FIELD
        }
        if (!ok) break;
    }
    if (ferror(file)) ok = false;
    fclose(file);
    if (!ok) return false;

    if (!has_value(settings->contours_state) || !has_value(settings->contours_command) ||
        !has_value(settings->segmentation_state) || !has_value(settings->segmentation_command) ||
        !has_value(settings->scene_sensitivity_state) || !has_value(settings->scene_sensitivity_command) ||
        !has_value(settings->discovery_contours) || !has_value(settings->discovery_segmentation) ||
        !has_value(settings->discovery_scene_sensitivity)) return false;
    for (int q = 0; q < TERRAIN_MQTT_QUADRANTS; ++q) {
        if (!has_value(settings->redraw_state[q]) || !has_value(settings->redraw_command[q]) ||
            !has_value(settings->minimum_light_state[q]) || !has_value(settings->minimum_light_command[q]) ||
            !has_value(settings->discovery_redraw[q]) || !has_value(settings->discovery_minimum_light[q])) return false;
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

static json_object *device(bool motion_device) {
    json_object *result = json_object_new_object();
    json_object *identifiers = json_object_new_array();
    json_object_array_add(identifiers,
        json_object_new_string(motion_device ? "motion_tracker" : "encodedpi_motion_tracker"));
    json_object_object_add(result, "identifiers", identifiers);
    json_object_object_add(result, "name",
        json_object_new_string(motion_device ? "Motion Tracker" : "Terrain Mapper"));
    json_object_object_add(result, "manufacturer", json_object_new_string("Video Pipeline"));
    json_object_object_add(result, "model", json_object_new_string(
        motion_device ? "Four-quadrant pixel motion detector" : "Cached scene segmentation maps"));
    return result;
}

static json_object *switch_config(const char *name,
                                  const char *unique_id, const char *entity_id,
                                  const char *command, const char *state,
                                  const char *availability, bool motion_device) {
    json_object *config = json_object_new_object();
    json_object_object_add(config, "name", json_object_new_string(name));
    json_object_object_add(config, "unique_id", json_object_new_string(unique_id));
    json_object_object_add(config, "default_entity_id", json_object_new_string(entity_id));
    json_object_object_add(config, "command_topic", json_object_new_string(command));
    json_object_object_add(config, "state_topic", json_object_new_string(state));
    json_object_object_add(config, "payload_on", json_object_new_string("ON"));
    json_object_object_add(config, "payload_off", json_object_new_string("OFF"));
    json_object_object_add(config, "state_on", json_object_new_string("ON"));
    json_object_object_add(config, "state_off", json_object_new_string("OFF"));
    json_object_object_add(config, "availability_topic", json_object_new_string(availability));
    json_object_object_add(config, "device", device(motion_device));
    return config;
}

static void number(MqttClient *client, const char *topic, const char *name,
                   const char *unique_id, const char *entity_id, const char *command,
                   const char *state, int minimum, int maximum, const char *unit) {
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
    json_object_object_add(config, "device", device(false));
    discovery(client, topic, config);
}

void terrain_mqtt_subscribe(const TerrainMqtt *settings, MqttClient *client) {
    if (!settings || !client) return;
    mqtt_client_subscribe(client, settings->contours_command);
    mqtt_client_subscribe(client, settings->segmentation_command);
    for (int q = 0; q < TERRAIN_MQTT_QUADRANTS; ++q) {
        mqtt_client_subscribe(client, settings->redraw_command[q]);
        mqtt_client_subscribe(client, settings->minimum_light_command[q]);
    }
}

void terrain_mqtt_publish_discovery(const TerrainMqtt *settings, MqttClient *client,
                                    const char *service_availability) {
    if (!settings || !client || !service_availability) return;
    discovery(client, settings->discovery_contours,
        switch_config("Motion Contours", "encodedpi_motion_contours",
                      "switch.encodedpi_motion_contours", settings->contours_command,
                      settings->contours_state, service_availability, true));
    discovery(client, settings->discovery_segmentation,
        switch_config("Terrain Mapper", "encodedpi_segmentation_overlay",
                      "switch.encodedpi_segmentation_overlay", settings->segmentation_command,
                      settings->segmentation_state, service_availability, false));
    for (int q = 0; q < TERRAIN_MQTT_QUADRANTS; ++q) {
        char name[64], unique_id[96], entity_id[112];
        snprintf(name, sizeof name, "Terrain Redraw Sensitivity Q%d", q + 1);
        snprintf(unique_id, sizeof unique_id, "encodedpi_terrain_redraw_sensitivity_q%d", q + 1);
        snprintf(entity_id, sizeof entity_id, "number.encodedpi_terrain_redraw_sensitivity_q%d", q + 1);
        number(client, settings->discovery_redraw[q], name, unique_id, entity_id,
               settings->redraw_command[q], settings->redraw_state[q], 1, 10, NULL);

        snprintf(name, sizeof name, "Terrain Minimum Light Q%d", q + 1);
        snprintf(unique_id, sizeof unique_id, "encodedpi_terrain_minimum_light_q%d", q + 1);
        snprintf(entity_id, sizeof entity_id, "number.encodedpi_terrain_minimum_light_q%d", q + 1);
        number(client, settings->discovery_minimum_light[q], name, unique_id, entity_id,
               settings->minimum_light_command[q], settings->minimum_light_state[q], 0, 255, "luma");
    }
    publish(client, settings->discovery_scene_sensitivity, "", true);
}

TerrainMqttCommand terrain_mqtt_parse_command(const TerrainMqtt *settings,
                                               const char *topic, const char *payload) {
    TerrainMqttCommand result = {TERRAIN_MQTT_NO_COMMAND, -1, 0};
    if (!settings || !topic || !payload) return result;
    if (!strcmp(topic, settings->contours_command) || !strcmp(topic, settings->segmentation_command)) {
        if (strcmp(payload, "ON") && strcmp(payload, "OFF")) return result;
        return (TerrainMqttCommand){!strcmp(topic, settings->contours_command) ?
            TERRAIN_MQTT_SET_CONTOURS : TERRAIN_MQTT_SET_SEGMENTATION,
            -1, !strcmp(payload, "ON")};
    }
    int quadrant = -1;
    TerrainMqttCommandType type = TERRAIN_MQTT_NO_COMMAND;
    int maximum = 10;
    int minimum = 1;
    for (int q = 0; q < TERRAIN_MQTT_QUADRANTS; ++q) {
        if (!strcmp(topic, settings->redraw_command[q])) {
            quadrant = q;
            type = TERRAIN_MQTT_SET_REDRAW_SENSITIVITY;
        } else if (!strcmp(topic, settings->minimum_light_command[q])) {
            quadrant = q;
            type = TERRAIN_MQTT_SET_MINIMUM_LIGHT;
            minimum = 0;
            maximum = 255;
        }
    }
    if (quadrant < 0) return result;
    char *end = NULL;
    long value = strtol(payload, &end, 10);
    if (end == payload || *end || value < minimum || value > maximum) return result;
    return (TerrainMqttCommand){type, quadrant, (int)value};
}

void terrain_mqtt_publish_controls(const TerrainMqtt *settings, MqttClient *client,
                                  bool contours_enabled, bool segmentation_enabled,
                                  int scene_sensitivity,
                                  const int redraw[TERRAIN_MQTT_QUADRANTS],
                                  const int minimum_light[TERRAIN_MQTT_QUADRANTS]) {
    if (!settings || !client) return;
    publish(client, settings->contours_state, contours_enabled ? "ON" : "OFF", true);
    publish(client, settings->segmentation_state, segmentation_enabled ? "ON" : "OFF", true);
    char value[16];
    snprintf(value, sizeof value, "%d", scene_sensitivity);
    publish(client, settings->scene_sensitivity_state, value, true);
    for (int q = 0; q < TERRAIN_MQTT_QUADRANTS; ++q) {
        if (redraw) {
            snprintf(value, sizeof value, "%d", redraw[q]);
            publish(client, settings->redraw_state[q], value, true);
        }
        if (minimum_light) {
            snprintf(value, sizeof value, "%d", minimum_light[q]);
            publish(client, settings->minimum_light_state[q], value, true);
        }
    }
}
