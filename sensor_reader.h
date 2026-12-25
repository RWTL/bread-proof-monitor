#pragma once

#include "app_state.h"

void beginSensors(AppState& state);
bool doughProbeConnected();
void readSensors(AppState& state);
bool captureStableDistanceMm(AppState& state, float& distanceMm);

void setDoughProbeEnabled(AppState& state, bool enabled);
