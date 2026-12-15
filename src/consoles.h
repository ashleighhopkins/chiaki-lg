#pragma once
#include "pairing.h"
#include <json-c/json.h>

// UI thread, after stopping the library worker. Confirm replacement before
// calling. session_fields is borrowed and optional. Reload config on success.
bool consoles_pair(const char *path, const PairingResult *result, const char *account_b64,
                   const char *online_name, json_object *session_fields);
// Inactive consoles only. Returns number written, indexed from zero.
int consoles_list(const char *path, char names[][128], int capacity);
bool consoles_switch(const char *path, int index);
