#pragma once

#include <Arduino.h>
#include <Preferences.h>

#include "app_state.h"

// Returns false without changing settings if a saved password would be reused
// for a different broker, port, or username. An empty host clears credentials.
bool saveHomeAssistantConfig(Preferences& prefs, AppState& state, const String& host,
                             uint16_t port, const String& username, const String& password);
void beginHomeAssistant(AppState& state);
void updateHomeAssistant(AppState& state, bool forcePublish = false);
