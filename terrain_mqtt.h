#pragma once

#include "mqtt.h"

#include <stdbool.h>

enum { TERRAIN_MQTT_QUADRANTS = 4 };

typedef struct {
    char contours_state[128];
    char contours_command[128];
    char segmentation_state[128];
    char segmentation_command[128];
    char scene_sensitivity_state[128];
    char scene_sensitivity_command[128];
    char redraw_state[TERRAIN_MQTT_QUADRANTS][128];
    char redraw_command[TERRAIN_MQTT_QUADRANTS][128];
    char minimum_light_state[TERRAIN_MQTT_QUADRANTS][128];
    char minimum_light_command[TERRAIN_MQTT_QUADRANTS][128];
    char discovery_contours[160];
    char discovery_segmentation[160];
    char discovery_scene_sensitivity[160];
    char discovery_redraw[TERRAIN_MQTT_QUADRANTS][160];
    char discovery_minimum_light[TERRAIN_MQTT_QUADRANTS][160];
} TerrainMqtt;

typedef enum {
    TERRAIN_MQTT_NO_COMMAND,
    TERRAIN_MQTT_SET_CONTOURS,
    TERRAIN_MQTT_SET_SEGMENTATION,
    TERRAIN_MQTT_SET_REDRAW_SENSITIVITY,
    TERRAIN_MQTT_SET_MINIMUM_LIGHT
} TerrainMqttCommandType;

typedef struct {
    TerrainMqttCommandType type;
    int quadrant;
    int value;
} TerrainMqttCommand;

bool terrain_mqtt_load(TerrainMqtt *settings, const char *topics_path);
void terrain_mqtt_subscribe(const TerrainMqtt *settings, MqttClient *client);
void terrain_mqtt_publish_discovery(const TerrainMqtt *settings, MqttClient *client,
                                    const char *service_availability);
TerrainMqttCommand terrain_mqtt_parse_command(const TerrainMqtt *settings,
                                               const char *topic, const char *payload);
void terrain_mqtt_publish_controls(const TerrainMqtt *settings, MqttClient *client,
                                  bool contours_enabled, bool segmentation_enabled,
                                  int scene_sensitivity,
                                  const int redraw[TERRAIN_MQTT_QUADRANTS],
                                  const int minimum_light[TERRAIN_MQTT_QUADRANTS]);
