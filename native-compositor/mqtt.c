#define _POSIX_C_SOURCE 200809L
#include "mqtt.h"

#include <ctype.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char host[256];
    int port;
    char username[256];
    char password[512];
} MqttConfig;

static bool config_load(MqttConfig *config) {
    const char *config_path = getenv("VIDEO_COMPOSER_MQTT_CONFIG");
    if (!config_path || !*config_path) {
        const char *host = getenv("VIDEO_COMPOSER_MQTT_HOST");
        const char *username = getenv("VIDEO_COMPOSER_MQTT_USERNAME");
        const char *password = getenv("VIDEO_COMPOSER_MQTT_PASSWORD");
        const char *port = getenv("VIDEO_COMPOSER_MQTT_PORT");
        if (host && *host) snprintf(config->host, sizeof config->host, "%s", host);
        if (username) snprintf(config->username, sizeof config->username, "%s", username);
        if (password) snprintf(config->password, sizeof config->password, "%s", password);
        if (port && *port) {
            char *end = NULL;
            long number = strtol(port, &end, 10);
            if (end != port && !*end && number > 0 && number <= 65535) config->port = (int)number;
        }
        return config->host[0] != '\0';
    }

    json_object *root = json_object_from_file(config_path);
    if (!root) return false;
    json_object *data = NULL, *entries = NULL;
    bool found = false;
    if (!json_object_object_get_ex(root, "data", &data) ||
        !json_object_object_get_ex(data, "entries", &entries) ||
        !json_object_is_type(entries, json_type_array)) {
        json_object_put(root);
        return false;
    }

    for (size_t index = 0; index < json_object_array_length(entries); ++index) {
        json_object *entry = json_object_array_get_idx(entries, index);
        json_object *domain = NULL, *entry_data = NULL;
        if (!json_object_object_get_ex(entry, "domain", &domain) ||
            !json_object_get_string(domain) || strcmp(json_object_get_string(domain), "mqtt") ||
            !json_object_object_get_ex(entry, "data", &entry_data)) continue;

        json_object *value = NULL;
        const char *host = "127.0.0.1", *username = "", *password = "";
        int port = 1883;
        if (json_object_object_get_ex(entry_data, "broker", &value) &&
            json_object_get_string(value) && json_object_get_string(value)[0]) host = json_object_get_string(value);
        if (json_object_object_get_ex(entry_data, "port", &value)) {
            int configured_port = json_object_get_int(value);
            if (configured_port > 0 && configured_port <= 65535) port = configured_port;
        }
        if (json_object_object_get_ex(entry_data, "username", &value) && json_object_get_string(value)) username = json_object_get_string(value);
        if (json_object_object_get_ex(entry_data, "password", &value) && json_object_get_string(value)) password = json_object_get_string(value);

        snprintf(config->host, sizeof config->host, "%s", host);
        snprintf(config->username, sizeof config->username, "%s", username);
        snprintf(config->password, sizeof config->password, "%s", password);
        config->port = port;
        found = true;
        break;
    }
    json_object_put(root);

    const char *host = getenv("VIDEO_COMPOSER_MQTT_HOST");
    const char *username = getenv("VIDEO_COMPOSER_MQTT_USERNAME");
    const char *password = getenv("VIDEO_COMPOSER_MQTT_PASSWORD");
    const char *port = getenv("VIDEO_COMPOSER_MQTT_PORT");
    if (host && *host) snprintf(config->host, sizeof config->host, "%s", host);
    if (username) snprintf(config->username, sizeof config->username, "%s", username);
    if (password) snprintf(config->password, sizeof config->password, "%s", password);
    if (port && *port) {
        char *end = NULL;
        long number = strtol(port, &end, 10);
        if (end != port && !*end && number > 0 && number <= 65535) config->port = (int)number;
    }
    return found && config->host[0] != '\0';
}

static void connected(struct mosquitto *handle, void *userdata, int result) {
    MqttClient *client = userdata;
    if (result != 0) {
        fprintf(stderr, "motion-tracker: MQTT connection failed (%d)\n", result);
        return;
    }
    atomic_store(&client->connected, true);
    if (client->callbacks.on_connect)
        client->callbacks.on_connect(client->callbacks.context, client);
    (void)handle;
}

static void disconnected(struct mosquitto *handle, void *userdata, int result) {
    MqttClient *client = userdata;
    atomic_store(&client->connected, false);
    if (client->callbacks.on_disconnect)
        client->callbacks.on_disconnect(client->callbacks.context, client);
    (void)handle;
    (void)result;
}

static void received(struct mosquitto *handle, void *userdata,
                     const struct mosquitto_message *message) {
    MqttClient *client = userdata;
    if (!message || !message->topic || message->payloadlen <= 0 ||
        message->payloadlen >= 32 || !client->callbacks.on_message) return;
    char payload[32];
    memcpy(payload, message->payload, (size_t)message->payloadlen);
    payload[message->payloadlen] = '\0';
    for (char *p = payload; *p; ++p) *p = (char)toupper((unsigned char)*p);
    client->callbacks.on_message(client->callbacks.context, message->topic, payload);
    (void)handle;
}

bool mqtt_client_start(MqttClient *client, bool enabled, const char *availability_topic,
                       const MqttCallbacks *callbacks) {
    if (!client) return false;
    memset(client, 0, sizeof *client);
    atomic_init(&client->connected, false);
    client->enabled = enabled;
    if (callbacks) client->callbacks = *callbacks;
    if (!enabled) return true;
    if (!availability_topic || !*availability_topic) return false;

    MqttConfig config = {.host = "127.0.0.1", .port = 1883};
    if (!config_load(&config)) return false;
    if (mosquitto_lib_init() != MOSQ_ERR_SUCCESS) return false;
    const char *client_id = getenv("VIDEO_COMPOSER_MQTT_CLIENT_ID");
    client->handle = mosquitto_new(client_id && *client_id ? client_id : "encodedpi-motion-tracker", true, client);
    if (!client->handle) {
        mosquitto_lib_cleanup();
        return false;
    }
    if (config.username[0] &&
        mosquitto_username_pw_set(client->handle, config.username, config.password) != MOSQ_ERR_SUCCESS) {
        mosquitto_destroy(client->handle);
        client->handle = NULL;
        mosquitto_lib_cleanup();
        return false;
    }
    mosquitto_connect_callback_set(client->handle, connected);
    mosquitto_disconnect_callback_set(client->handle, disconnected);
    mosquitto_message_callback_set(client->handle, received);
    if (mosquitto_will_set(client->handle, availability_topic, 7, "offline", 1, true) != MOSQ_ERR_SUCCESS ||
        mosquitto_connect_async(client->handle, config.host, config.port, 45) != MOSQ_ERR_SUCCESS ||
        mosquitto_loop_start(client->handle) != MOSQ_ERR_SUCCESS) {
        mosquitto_destroy(client->handle);
        client->handle = NULL;
        mosquitto_lib_cleanup();
        return false;
    }
    return true;
}

void mqtt_client_stop(MqttClient *client) {
    if (!client || !client->handle) return;
    mosquitto_loop_stop(client->handle, true);
    mosquitto_disconnect(client->handle);
    mosquitto_destroy(client->handle);
    client->handle = NULL;
    atomic_store(&client->connected, false);
    mosquitto_lib_cleanup();
}

bool mqtt_client_connected(const MqttClient *client) {
    return client && client->enabled && atomic_load(&client->connected);
}

int mqtt_client_publish(MqttClient *client, const char *topic, const char *payload, bool retain) {
    if (!mqtt_client_connected(client) || !client->handle || !topic || !payload)
        return MOSQ_ERR_NO_CONN;
    return mosquitto_publish(client->handle, NULL, topic, (int)strlen(payload), payload, 1, retain);
}

int mqtt_client_subscribe(MqttClient *client, const char *topic) {
    if (!mqtt_client_connected(client) || !client->handle || !topic)
        return MOSQ_ERR_NO_CONN;
    return mosquitto_subscribe(client->handle, NULL, topic, 1);
}
