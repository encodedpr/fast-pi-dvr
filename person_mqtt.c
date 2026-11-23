#define _POSIX_C_SOURCE 200809L
#include "person_mqtt.h"

#include <json-c/json.h>
#include <mosquitto.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy_default(char *destination, size_t capacity, const char *value) {
    snprintf(destination, capacity, "%s", value);
}

static void defaults(PersonMqtt *settings) {
    memset(settings, 0, sizeof *settings);
    settings->enabled = true;
    copy_default(settings->availability, sizeof settings->availability, "encodedpi/people_tracker/availability");
    copy_default(settings->state, sizeof settings->state, "encodedpi/people_tracker/people/state");
    copy_default(settings->distance_state, sizeof settings->distance_state, "encodedpi/people_tracker/distance/state");
    copy_default(settings->tracker_state, sizeof settings->tracker_state, "encodedpi/motion_tracker/person_tracker/state");
    copy_default(settings->tracker_command, sizeof settings->tracker_command, "encodedpi/motion_tracker/person_tracker/set");
    copy_default(settings->discovery_sensor, sizeof settings->discovery_sensor, "homeassistant/binary_sensor/encodedpi_people/config");
    copy_default(settings->discovery_distance, sizeof settings->discovery_distance, "homeassistant/sensor/encodedpi_people_distance/config");
    copy_default(settings->discovery_tracker, sizeof settings->discovery_tracker, "homeassistant/switch/encodedpi_person_tracker/config");
    copy_default(settings->device_identifier, sizeof settings->device_identifier, "people_detector");
    copy_default(settings->device_name, sizeof settings->device_name, "People Detector");
    copy_default(settings->device_manufacturer, sizeof settings->device_manufacturer, "Video Pipeline");
    copy_default(settings->device_model, sizeof settings->device_model, "Four-quadrant NanoDet worker");
    for (int q = 0; q < PERSON_MQTT_QUADRANTS; ++q) {
        char value[192];
        snprintf(value, sizeof value, "encodedpi/people_tracker/people/q%d/state", q + 1);
        copy_default(settings->quadrant_state[q], sizeof settings->quadrant_state[q], value);
        snprintf(value, sizeof value, "encodedpi/people_tracker/sensitivity/q%d/state", q + 1);
        copy_default(settings->sensitivity_state[q], sizeof settings->sensitivity_state[q], value);
        snprintf(value, sizeof value, "encodedpi/people_tracker/sensitivity/q%d/set", q + 1);
        copy_default(settings->sensitivity_command[q], sizeof settings->sensitivity_command[q], value);
        snprintf(value, sizeof value, "homeassistant/binary_sensor/encodedpi_people_q%d/config", q + 1);
        copy_default(settings->discovery_quadrant[q], sizeof settings->discovery_quadrant[q], value);
        snprintf(value, sizeof value, "homeassistant/number/encodedpi_person_sensitivity_q%d/config", q + 1);
        copy_default(settings->discovery_sensitivity[q], sizeof settings->discovery_sensitivity[q], value);
        snprintf(value, sizeof value, "encodedpi/people_tracker/distance/q%d/state", q + 1);
        copy_default(settings->quadrant_distance_state[q], sizeof settings->quadrant_distance_state[q], value);
        snprintf(value, sizeof value, "homeassistant/sensor/encodedpi_people_distance_q%d/config", q + 1);
        copy_default(settings->discovery_quadrant_distance[q], sizeof settings->discovery_quadrant_distance[q], value);
    }
}

bool person_mqtt_load(PersonMqtt *settings, const char *path) {
    if (!settings) return false;
    defaults(settings);
    if (!path || !*path) return false;
    FILE *file = fopen(path, "r");
    if (!file) return false;
    char line[512];
    bool ok = true;
    while (fgets(line, sizeof line, file)) {
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
        char *equals = strchr(line, '=');
        if (!equals) continue;
        *equals++ = '\0';
        equals[strcspn(equals, "\r\n")] = '\0';
        if (strlen(equals) >= 192) { ok = false; break; }
        if (!strcmp(line, "enabled")) {
            if (!strcmp(equals, "on")) settings->enabled = true;
            else if (!strcmp(equals, "off")) settings->enabled = false;
            else { ok = false; break; }
            continue;
        }
        char key[64];
        bool found = false;
#define FIELD(name, field) if (!strcmp(line, name)) { \
            if (strlen(equals) >= sizeof settings->field) ok = false; \
            else copy_default(settings->field, sizeof settings->field, equals); \
            found = true; \
        }
        FIELD("availability", availability)
        FIELD("state", state)
        FIELD("distance_state", distance_state)
        FIELD("tracker_state", tracker_state)
        FIELD("tracker_command", tracker_command)
        FIELD("discovery_sensor", discovery_sensor)
        FIELD("discovery_distance", discovery_distance)
        FIELD("discovery_tracker", discovery_tracker)
        FIELD("device_identifier", device_identifier)
        FIELD("device_name", device_name)
        FIELD("device_manufacturer", device_manufacturer)
        FIELD("device_model", device_model)
#undef FIELD
        for (int q = 0; q < PERSON_MQTT_QUADRANTS; ++q) {
#define QUAD_FIELD(prefix, member, buffer) do { \
            snprintf(key, sizeof key, prefix "_q%d", q + 1); \
            if (!strcmp(line, key)) { \
                if (strlen(equals) >= sizeof settings->member[q]) ok = false; \
                else copy_default(settings->member[q], sizeof settings->member[q], equals); \
                found = true; \
            } \
        } while (0)
            QUAD_FIELD("quadrant_state", quadrant_state, key);
            QUAD_FIELD("sensitivity_state", sensitivity_state, key);
            QUAD_FIELD("sensitivity_command", sensitivity_command, key);
            QUAD_FIELD("discovery_quadrant", discovery_quadrant, key);
            QUAD_FIELD("discovery_sensitivity", discovery_sensitivity, key);
            QUAD_FIELD("quadrant_distance_state", quadrant_distance_state, key);
            QUAD_FIELD("discovery_quadrant_distance", discovery_quadrant_distance, key);
#undef QUAD_FIELD
        }
        (void)found;
        if (!ok) break;
    }
    if (ferror(file)) ok = false;
    fclose(file);
    return ok;
}

static int publish(MqttClient *client, const char *topic, const char *payload) {
    if (!client || !topic || !*topic || !payload) return MOSQ_ERR_INVAL;
    return mqtt_client_publish(client, topic, payload, true);
}

static void publish_discovery(MqttClient *client, const char *topic, json_object *payload) {
    publish(client, topic, json_object_to_json_string_ext(payload, JSON_C_TO_STRING_PLAIN));
    json_object_put(payload);
}

static json_object *device(const PersonMqtt *settings) {
    json_object *result = json_object_new_object();
    json_object *ids = json_object_new_array();
    json_object_array_add(ids, json_object_new_string(settings->device_identifier));
    json_object_object_add(result, "identifiers", ids);
    json_object_object_add(result, "name", json_object_new_string(settings->device_name));
    json_object_object_add(result, "manufacturer", json_object_new_string(settings->device_manufacturer));
    json_object_object_add(result, "model", json_object_new_string(settings->device_model));
    return result;
}

static json_object *binary_sensor(const PersonMqtt *settings, const char *name,
                                  const char *unique_id, const char *entity_id,
                                  const char *state, const char *service_availability,
                                  const char *device_class) {
    json_object *config = json_object_new_object();
    json_object_object_add(config, "name", json_object_new_string(name));
    json_object_object_add(config, "unique_id", json_object_new_string(unique_id));
    json_object_object_add(config, "default_entity_id", json_object_new_string(entity_id));
    json_object_object_add(config, "device_class", json_object_new_string(device_class));
    json_object_object_add(config, "state_topic", json_object_new_string(state));
    json_object_object_add(config, "payload_on", json_object_new_string("ON"));
    json_object_object_add(config, "payload_off", json_object_new_string("OFF"));
    json_object *availability = json_object_new_array();
    const char *topics[] = {service_availability, settings->availability};
    for (int i = 0; i < 2; ++i) {
        json_object *entry = json_object_new_object();
        json_object_object_add(entry, "topic", json_object_new_string(topics[i]));
        json_object_array_add(availability, entry);
    }
    json_object_object_add(config, "availability", availability);
    json_object_object_add(config, "availability_mode", json_object_new_string("all"));
    json_object_object_add(config, "device", device(settings));
    return config;
}

static json_object *switch_config(const PersonMqtt *settings) {
    json_object *config = json_object_new_object();
    json_object_object_add(config, "name", json_object_new_string("Person Tracker"));
    json_object_object_add(config, "unique_id", json_object_new_string("encodedpi_person_tracker"));
    json_object_object_add(config, "default_entity_id", json_object_new_string("switch.encodedpi_person_tracker"));
    json_object_object_add(config, "command_topic", json_object_new_string(settings->tracker_command));
    json_object_object_add(config, "state_topic", json_object_new_string(settings->tracker_state));
    json_object_object_add(config, "payload_on", json_object_new_string("ON"));
    json_object_object_add(config, "payload_off", json_object_new_string("OFF"));
    json_object_object_add(config, "state_on", json_object_new_string("ON"));
    json_object_object_add(config, "state_off", json_object_new_string("OFF"));
    json_object_object_add(config, "availability_topic", json_object_new_string(settings->availability));
    json_object_object_add(config, "device", device(settings));
    return config;
}

static json_object *number_config(const PersonMqtt *settings, int quadrant) {
    char name[64], unique_id[96], entity_id[112];
    snprintf(name, sizeof name, "Person Sensitivity Quadrant %d", quadrant + 1);
    snprintf(unique_id, sizeof unique_id, "encodedpi_person_sensitivity_q%d", quadrant + 1);
    snprintf(entity_id, sizeof entity_id, "number.encodedpi_person_sensitivity_q%d", quadrant + 1);
    json_object *config = json_object_new_object();
    json_object_object_add(config, "name", json_object_new_string(name));
    json_object_object_add(config, "unique_id", json_object_new_string(unique_id));
    json_object_object_add(config, "default_entity_id", json_object_new_string(entity_id));
    json_object_object_add(config, "command_topic", json_object_new_string(settings->sensitivity_command[quadrant]));
    json_object_object_add(config, "state_topic", json_object_new_string(settings->sensitivity_state[quadrant]));
    json_object_object_add(config, "min", json_object_new_int(1));
    json_object_object_add(config, "max", json_object_new_int(10));
    json_object_object_add(config, "step", json_object_new_int(1));
    json_object_object_add(config, "mode", json_object_new_string("slider"));
    json_object_object_add(config, "device", device(settings));
    return config;
}

static json_object *distance_config(const PersonMqtt *settings, const char *name,
                                    const char *unique_id, const char *entity_id,
                                    const char *state, const char *service_availability) {
    json_object *config = json_object_new_object();
    json_object_object_add(config, "name", json_object_new_string(name));
    json_object_object_add(config, "unique_id", json_object_new_string(unique_id));
    json_object_object_add(config, "default_entity_id", json_object_new_string(entity_id));
    json_object_object_add(config, "state_topic", json_object_new_string(state));
    json_object_object_add(config, "unit_of_measurement", json_object_new_string("m"));
    json_object_object_add(config, "device_class", json_object_new_string("distance"));
    json_object_object_add(config, "state_class", json_object_new_string("measurement"));
    json_object *availability = json_object_new_array();
    const char *availability_topics[] = {service_availability, settings->availability};
    for (int i = 0; i < 2; ++i) {
        json_object *entry = json_object_new_object();
        json_object_object_add(entry, "topic", json_object_new_string(availability_topics[i]));
        json_object_array_add(availability, entry);
    }
    json_object_object_add(config, "availability", availability);
    json_object_object_add(config, "availability_mode", json_object_new_string("all"));
    json_object_object_add(config, "device", device(settings));
    return config;
}

void person_mqtt_publish_discovery(const PersonMqtt *settings, MqttClient *client,
                                   const char *service_availability) {
    if (!settings || !client) return;
    if (!settings->enabled) {
        publish(client, settings->discovery_sensor, "");
        publish(client, settings->discovery_distance, "");
        publish(client, settings->discovery_tracker, "");
        for (int q = 0; q < PERSON_MQTT_QUADRANTS; ++q) {
            publish(client, settings->discovery_quadrant[q], "");
            publish(client, settings->discovery_sensitivity[q], "");
            publish(client, settings->discovery_quadrant_distance[q], "");
        }
        return;
    }
    publish_discovery(client, settings->discovery_sensor,
        binary_sensor(settings, "People Detected", "encodedpi_people_detected",
                      "binary_sensor.encodedpi_people", settings->state,
                      service_availability, "occupancy"));
    publish_discovery(client, settings->discovery_tracker, switch_config(settings));
    publish_discovery(client, settings->discovery_distance,
        distance_config(settings, "People Distance", "encodedpi_people_distance",
                        "sensor.encodedpi_people_distance", settings->distance_state,
                        service_availability));
    for (int q = 0; q < PERSON_MQTT_QUADRANTS; ++q) {
        char name[64], unique_id[96], entity_id[112];
        snprintf(name, sizeof name, "People Quadrant %d", q + 1);
        snprintf(unique_id, sizeof unique_id, "encodedpi_people_detected_q%d", q + 1);
        snprintf(entity_id, sizeof entity_id, "binary_sensor.encodedpi_people_q%d", q + 1);
        publish_discovery(client, settings->discovery_quadrant[q],
            binary_sensor(settings, name, unique_id, entity_id,
                          settings->quadrant_state[q], service_availability, "occupancy"));
        publish_discovery(client, settings->discovery_sensitivity[q], number_config(settings, q));
        snprintf(name, sizeof name, "People Distance Quadrant %d", q + 1);
        snprintf(unique_id, sizeof unique_id, "encodedpi_people_distance_q%d", q + 1);
        snprintf(entity_id, sizeof entity_id, "sensor.encodedpi_people_distance_q%d", q + 1);
        publish_discovery(client, settings->discovery_quadrant_distance[q],
            distance_config(settings, name, unique_id, entity_id,
                            settings->quadrant_distance_state[q], service_availability));
    }
}

void person_mqtt_subscribe(const PersonMqtt *settings, MqttClient *client) {
    if (!settings || !settings->enabled || !client) return;
    mqtt_client_subscribe(client, settings->tracker_command);
    for (int q = 0; q < PERSON_MQTT_QUADRANTS; ++q)
        mqtt_client_subscribe(client, settings->sensitivity_command[q]);
}

PersonMqttCommand person_mqtt_parse_command(const PersonMqtt *settings,
                                            const char *topic, const char *payload) {
    PersonMqttCommand result = {PERSON_MQTT_NO_COMMAND, -1, 0};
    if (!settings || !settings->enabled || !topic || !payload) return result;
    if (!strcmp(topic, settings->tracker_command)) {
        if (!strcmp(payload, "ON") || !strcmp(payload, "on"))
            return (PersonMqttCommand){PERSON_MQTT_SET_TRACKER, -1, 1};
        if (!strcmp(payload, "OFF") || !strcmp(payload, "off"))
            return (PersonMqttCommand){PERSON_MQTT_SET_TRACKER, -1, 0};
        return result;
    }
    for (int q = 0; q < PERSON_MQTT_QUADRANTS; ++q) {
        if (strcmp(topic, settings->sensitivity_command[q])) continue;
        char *end = NULL;
        long value = strtol(payload, &end, 10);
        if (end == payload || *end || value < 1 || value > 10) return result;
        return (PersonMqttCommand){PERSON_MQTT_SET_SENSITIVITY, q, (int)value};
    }
    return result;
}

void person_mqtt_publish_controls(const PersonMqtt *settings, MqttClient *client,
                                  bool tracker_enabled, const int sensitivity[PERSON_MQTT_QUADRANTS]) {
    if (!settings || !settings->enabled || !client) return;
    publish(client, settings->tracker_state, tracker_enabled ? "ON" : "OFF");
    if (!sensitivity) return;
    for (int q = 0; q < PERSON_MQTT_QUADRANTS; ++q) {
        char value[8];
        snprintf(value, sizeof value, "%d", sensitivity[q]);
        publish(client, settings->sensitivity_state[q], value);
    }
}

void person_mqtt_publish_detection(const PersonMqtt *settings, MqttClient *client,
                                   bool available, bool detected,
                                   const bool quadrant_detected[PERSON_MQTT_QUADRANTS]) {
    if (!settings || !settings->enabled || !client) return;
    publish(client, settings->availability, available ? "online" : "offline");
    publish(client, settings->state, detected ? "ON" : "OFF");
    if (!quadrant_detected) return;
    for (int q = 0; q < PERSON_MQTT_QUADRANTS; ++q)
        publish(client, settings->quadrant_state[q], quadrant_detected[q] ? "ON" : "OFF");
}

void person_mqtt_publish_distances(const PersonMqtt *settings, MqttClient *client,
                                   double global_distance_m,
                                   const double quadrant_distance_m[PERSON_MQTT_QUADRANTS]) {
    if (!settings || !settings->enabled || !client) return;
    char value[48];
    if (!isfinite(global_distance_m) || global_distance_m < 0.0) {
        publish(client, settings->distance_state, "unknown");
    } else {
        snprintf(value, sizeof value, "%.2f", global_distance_m);
        publish(client, settings->distance_state, value);
    }
    if (!quadrant_distance_m) return;
    for (int q = 0; q < PERSON_MQTT_QUADRANTS; ++q) {
        if (!isfinite(quadrant_distance_m[q]) || quadrant_distance_m[q] < 0.0) {
            publish(client, settings->quadrant_distance_state[q], "unknown");
        } else {
            snprintf(value, sizeof value, "%.2f", quadrant_distance_m[q]);
            publish(client, settings->quadrant_distance_state[q], value);
        }
    }
}
