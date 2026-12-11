#include "windows_controls.h"
#include <glib.h>
#include <stdio.h>
#include <string.h>
#include <io.h>
#include <windows.h>
#include "windows_file_replace.h"

static GMutex guard;
static const char *ids[] = {"motion_contours", "terrain_overlay", "person_overlay"};
static const char *keys[] = {"motion_overlay_enabled", "segmentation_enabled", "person_tracker_enabled"};

static char *load(const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    GString *text = g_string_new(NULL);
    char buffer[4096];
    size_t amount;
    while ((amount = fread(buffer, 1, sizeof buffer, file)) != 0) {
        if (text->len + amount > 65536) { fclose(file); g_string_free(text, TRUE); return NULL; }
        g_string_append_len(text, buffer, (gssize)amount);
    }
    bool ok = !ferror(file);
    fclose(file);
    if (!ok) { g_string_free(text, TRUE); return NULL; }
    return g_string_free(text, FALSE);
}

static bool save(const char *path, const char *contents) {
    char *temporary = g_strconcat(path, ".controls.tmp", NULL);
    FILE *file = fopen(temporary, "wb");
    bool ok = false;
    if (file) {
        size_t size = strlen(contents);
        ok = fwrite(contents, 1, size, file) == size;
        if (fflush(file) != 0) ok = false;
        if (ok && _commit(_fileno(file)) != 0) ok = false;
        if (fclose(file) != 0) ok = false;
        if (ok && !windows_replace_file(temporary, path)) ok = false;
    }
    if (!ok) remove(temporary);
    g_free(temporary);
    return ok;
}

bool windows_motion_controls_call(const char *path, const char *request, json_object **result) {
    json_object *command = json_tokener_parse(request), *op = NULL, *id = NULL, *enabled = NULL;
    if (!command || !json_object_object_get_ex(command, "op", &op) ||
        !json_object_is_type(op, json_type_string)) {
        if (command) json_object_put(command);
        return false;
    }
    bool setting = !strcmp(json_object_get_string(op), "set");
    if (!setting && strcmp(json_object_get_string(op), "get")) { json_object_put(command); return false; }
    int selected = -1;
    if (setting) {
        if (!json_object_object_get_ex(command, "id", &id) || !json_object_is_type(id, json_type_string) ||
            !json_object_object_get_ex(command, "enabled", &enabled) || !json_object_is_type(enabled, json_type_boolean)) {
            json_object_put(command); return false;
        }
        for (int i = 0; i < 3; ++i)
            if (!strcmp(json_object_get_string(id), ids[i])) selected = i;
        if (selected < 0) { json_object_put(command); return false; }
    }
    g_mutex_lock(&guard);
    char *text = load(path);
    bool ok = text != NULL;
    if (ok) {
        char **lines = g_strsplit(text, "\n", -1);
        bool states[] = {true, false, true};
        GString *updated = g_string_new(NULL);
        bool found = false;
        for (size_t n = 0; lines[n]; ++n) {
            char *line = lines[n];
            line[strcspn(line, "\r")] = 0;
            bool replaced = false;
            for (int i = 0; i < 3; ++i) {
                size_t size = strlen(keys[i]);
                if (!strncmp(line, keys[i], size) && line[size] == '=') {
                    states[i] = !strcmp(line + size + 1, "on");
                    if (setting && selected == i) {
                        g_string_append_printf(updated, "%s=%s\n", keys[i], json_object_get_boolean(enabled) ? "on" : "off");
                        states[i] = json_object_get_boolean(enabled);
                        found = replaced = true;
                    }
                }
            }
            if (!replaced && (*line || lines[n + 1])) g_string_append_printf(updated, "%s\n", line);
        }
        if (setting && !found) {
            states[selected] = json_object_get_boolean(enabled);
            g_string_append_printf(updated, "%s=%s\n", keys[selected], states[selected] ? "on" : "off");
        }
        if (setting) ok = save(path, updated->str);
        if (ok) {
            *result = json_object_new_object();
            json_object_object_add(*result, "ok", json_object_new_boolean(true));
            for (int i = 0; i < 3; ++i)
                json_object_object_add(*result, ids[i], json_object_new_boolean(states[i]));
        }
        g_string_free(updated, TRUE);
        g_strfreev(lines);
        g_free(text);
    }
    g_mutex_unlock(&guard);
    json_object_put(command);
    return ok;
}

