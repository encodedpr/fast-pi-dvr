#pragma once

#include <mosquitto.h>
#include <stdatomic.h>
#include <stdbool.h>

typedef struct MqttClient MqttClient;

typedef void (*MqttConnectHandler)(void *context, MqttClient *client);
typedef void (*MqttDisconnectHandler)(void *context, MqttClient *client);
typedef void (*MqttMessageHandler)(void *context, const char *topic, const char *payload);

typedef struct {
    void *context;
    MqttConnectHandler on_connect;
    MqttDisconnectHandler on_disconnect;
    MqttMessageHandler on_message;
} MqttCallbacks;

struct MqttClient {
    struct mosquitto *handle;
    atomic_bool connected;
    bool enabled;
    MqttCallbacks callbacks;
};

/* Owns the process's one broker connection; a disabled client starts successfully offline. */
bool mqtt_client_start(MqttClient *client, bool enabled, const char *availability_topic,
                       const MqttCallbacks *callbacks);
void mqtt_client_stop(MqttClient *client);
bool mqtt_client_connected(const MqttClient *client);
int mqtt_client_publish(MqttClient *client, const char *topic, const char *payload, bool retain);
int mqtt_client_subscribe(MqttClient *client, const char *topic);
