#pragma once

#include "mqtt.h"
#include <stdbool.h>

enum { PERSON_MQTT_QUADRANTS = 4 };
typedef struct PersonMqtt PersonMqtt;

typedef enum {
    PERSON_MQTT_NO_COMMAND,
    PERSON_MQTT_SET_TRACKER,
    PERSON_MQTT_SET_SENSITIVITY
} PersonMqttCommandType;

typedef struct {
    PersonMqttCommandType type;
    int quadrant;
    int value;
} PersonMqttCommand;

struct PersonMqtt {
    bool enabled;
    char availability[192];
    char state[192];
    char quadrant_state[PERSON_MQTT_QUADRANTS][192];
    char tracker_state[192];
    char tracker_command[192];
    char sensitivity_state[PERSON_MQTT_QUADRANTS][192];
    char sensitivity_command[PERSON_MQTT_QUADRANTS][192];
    char distance_state[192];
    char quadrant_distance_state[PERSON_MQTT_QUADRANTS][192];
    char discovery_sensor[192];
    char discovery_quadrant[PERSON_MQTT_QUADRANTS][192];
    char discovery_tracker[192];
    char discovery_sensitivity[PERSON_MQTT_QUADRANTS][192];
    char discovery_distance[192];
    char discovery_quadrant_distance[PERSON_MQTT_QUADRANTS][192];
    char device_identifier[128];
    char device_name[128];
    char device_manufacturer[128];
    char device_model[128];
};

/* Missing keys keep the documented defaults; malformed or oversized values fail loading. */
bool person_mqtt_load(PersonMqtt *settings, const char *path);
void person_mqtt_subscribe(const PersonMqtt *settings, MqttClient *client);
void person_mqtt_publish_discovery(const PersonMqtt *settings, MqttClient *client,
                                   const char *service_availability);
PersonMqttCommand person_mqtt_parse_command(const PersonMqtt *settings,
                                            const char *topic, const char *payload);
void person_mqtt_publish_controls(const PersonMqtt *settings, MqttClient *client,
                                  bool tracker_enabled, const int sensitivity[PERSON_MQTT_QUADRANTS]);
void person_mqtt_publish_detection(const PersonMqtt *settings, MqttClient *client,
                                   bool available, bool detected,
                                   const bool quadrant_detected[PERSON_MQTT_QUADRANTS]);
void person_mqtt_publish_distances(const PersonMqtt *settings, MqttClient *client,
                                   double global_distance_m,
                                   const double quadrant_distance_m[PERSON_MQTT_QUADRANTS]);
