#pragma once
#include <stdbool.h>
#include <json-c/json.h>
bool windows_motion_controls_call(const char *path, const char *request, json_object **result);

