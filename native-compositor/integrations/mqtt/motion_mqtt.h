#pragma once

#include "mqtt.h"

#include <stdbool.h>

enum { MOTION_MQTT_QUADRANTS = 4 };

typedef struct {
    char service_availability[128];
    char availability[128];
    char state[128];
    char quadrant_state[MOTION_MQTT_QUADRANTS][128];
    char tracker_state[128];
    char tracker_command[128];
    char rate_state[128];
    char rate_command[128];
    char sensitivity_state[MOTION_MQTT_QUADRANTS][128];
    char sensitivity_command[MOTION_MQTT_QUADRANTS][128];
    char discovery_sensor[160];
    char discovery_quadrant[MOTION_MQTT_QUADRANTS][160];
    char discovery_tracker[160];
    char discovery_rate[160];
    char discovery_sensitivity[MOTION_MQTT_QUADRANTS][160];
    char discovery_legacy_sensitivity[160];
} MotionMqtt;

typedef enum {
    MOTION_MQTT_NO_COMMAND,
    MOTION_MQTT_SET_TRACKER,
    MOTION_MQTT_SET_RATE,
    MOTION_MQTT_SET_SENSITIVITY
} MotionMqttCommandType;

typedef struct {
    MotionMqttCommandType type;
    int quadrant;
    int value;
} MotionMqttCommand;

bool motion_mqtt_load(MotionMqtt *settings, const char *topics_path);
void motion_mqtt_subscribe(const MotionMqtt *settings, MqttClient *client);
void motion_mqtt_publish_discovery(const MotionMqtt *settings, MqttClient *client);
MotionMqttCommand motion_mqtt_parse_command(const MotionMqtt *settings,
                                             const char *topic, const char *payload);
void motion_mqtt_publish_controls(const MotionMqtt *settings, MqttClient *client,
                                  bool tracker_enabled, const int sensitivity[MOTION_MQTT_QUADRANTS],
                                  int update_rate_hz);
void motion_mqtt_publish_detection(const MotionMqtt *settings, MqttClient *client,
                                   bool available, bool detected,
                                   const bool quadrant_detected[MOTION_MQTT_QUADRANTS]);
void motion_mqtt_publish_availability(const MotionMqtt *settings, MqttClient *client, bool available);
void motion_mqtt_publish_state(const MotionMqtt *settings, MqttClient *client, bool detected);
void motion_mqtt_publish_quadrant(const MotionMqtt *settings, MqttClient *client,
                                  int quadrant, bool detected);
