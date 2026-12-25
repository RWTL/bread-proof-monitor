#include "web_dashboard.h"

#include "notifications.h"
#include "home_assistant.h"
#include "outcome_feedback.h"
#include "proof_state.h"
#include "recipe_presets.h"
#include "sensor_reader.h"
#include "text_utils.h"
#include "web_assets.h"
#include "wifi_setup.h"

namespace {
WebServer* gServer = nullptr;
Preferences* gPrefs = nullptr;
AppState* gState = nullptr;
String gAdminPassword;
String gRequestToken;

String randomSecret() {
  String secret;
  for (int i = 0; i < 4; ++i) {
    char part[9];
    snprintf(part, sizeof(part), "%08lx", static_cast<unsigned long>(esp_random()));
    secret += part;
  }
  return secret;
}

bool authorizeRequest(bool requiresAdmin) {
  // A random custom header prevents cross-site form submissions and requests.
  if (gServer->method() == HTTP_POST && gServer->header("X-Proof-Token") != gRequestToken) {
    gServer->send(403, "text/plain", "Reload Proof Monitor before making changes.");
    return false;
  }
  // Only settings changes challenge for credentials; viewing and proof controls are public.
  if (requiresAdmin && !gServer->authenticate("admin", gAdminPassword.c_str())) {
    gServer->requestAuthentication(DIGEST_AUTH, "Proof Monitor");
    return false;
  }
  gServer->sendHeader("Cache-Control", "no-store");
  gServer->sendHeader("X-Frame-Options", "DENY");
  return true;
}

const char* jsonBool(bool value) {
  return value ? "true" : "false";
}

void persistState() {
  saveAppState(*gPrefs, *gState);
  gState->lastProgressSaveMillis = millis();
}

void reconcileProofStateWithTarget() {
  updateProofStateFromRise(*gState);
}

String liveDataJson(const AppState& state) {
  const bool canSetDistance = state.smoothedDistanceMm > 0.0f;

  String json = "{";
  json += "\"rise\":" + String(displayRisePercent(state), 0) + ",";
  json += "\"status\":\"" + jsonEscape(statusText(state)) + "\",";
  json += "\"proofState\":\"" + proofStateApiValue(state.proofState) + "\",";
  json += "\"profile\":\"" + jsonEscape(state.selectedRecipe) + "\",";
  json += "\"stage\":\"" + jsonEscape(state.selectedStage) + "\",";
  json += "\"target\":" + (proofTargetUnavailable(state) ? String("null") : String(displayedTargetRisePercent(state), 0)) + ",";
  json += "\"distance\":" + String(state.smoothedDistanceMm, 1) + ",";
  json += "\"currentHeight\":" + String(currentDoughHeightMm(state), 1) + ",";
  json += "\"startingHeight\":" + String(startingDoughHeightMm(state), 1) + ",";
  json += "\"temperature\":" + (proofTemperatureAvailable(state) ? String(state.temperatureF, 1) : String("null")) + ",";
  json += "\"doughProbeEnabled\":" + String(jsonBool(state.doughProbeEnabled)) + ",";
  json += "\"doughProbeAvailable\":" + String(jsonBool(state.doughProbeEnabled && proofTemperatureAvailable(state))) + ",";
  json += "\"ambientTemperature\":" + (state.ambientTemperatureReadingValid ? String(state.ambientTemperatureF, 1) : String("null")) + ",";
  json += "\"doughTemperature\":" + (state.doughProbeEnabled && proofTemperatureAvailable(state) ? String(state.doughTemperatureF, 1) : String("null")) + ",";
  json += "\"temperatureAvailable\":" + String(jsonBool(proofTemperatureAvailable(state))) + ",";
  json += "\"journeyGuideTarget\":" + (proofTemperatureAvailable(state) ? String(sourdoughJourneyGuideTarget(state), 2) : String("null")) + ",";
  json += "\"temperatureWarning\":" + String(jsonBool(proofTemperatureRequiredAndMissing(state))) + ",";
  json += "\"usingLastTemperature\":" + String(jsonBool(proofHasStartingHeight(state) && proofTemperatureRequiredAndMissing(state) && !proofTargetUnavailable(state))) + ",";
  json += "\"targetUnavailable\":" + String(jsonBool(proofTargetUnavailable(state))) + ",";
  json += "\"humidity\":" + String(state.humidityPercent, 1) + ",";
  json += "\"elapsed\":\"" + jsonEscape(elapsedText(state)) + "\",";
  const float remaining = estimatedRemainingSeconds(state);
  json += "\"remainingSeconds\":" + (remaining < 0 ? String("null") : String(remaining, 0)) + ",";
  json += "\"remainingTime\":\"" + jsonEscape(remainingTimeText(state)) + "\",";
  json += "\"phoneAlert\":\"" + phoneAlertText(state) + "\",";
  json += "\"homeAssistantConfigured\":" + String(jsonBool(!state.mqttHost.isEmpty())) + ",";
  json += "\"currentStep\":\"" + jsonEscape(currentStepTitle(state)) + "\",";
  json += "\"currentInstruction\":\"" + jsonEscape(currentStepInstruction(state)) + "\",";
  json += "\"upcomingStep\":\"" + jsonEscape(upcomingStepText(state)) + "\",";
  json += "\"nextStep\":\"" + jsonEscape(nextStepText(state)) + "\",";
  json += "\"showProfilePicker\":" + String(jsonBool(!state.recipeConfigured)) + ",";
  json += "\"needsDoughPrepLink\":" + String(jsonBool(proofAwaitingDoughPrep(state))) + ",";
  json += "\"canCompleteStep\":" + String(jsonBool(proofCanCompleteEvent(state))) + ",";
  json += "\"emptyDistance\":" + String(state.emptyDistanceMm, 1) + ",";
  json += "\"hasEmptySetup\":" + String(jsonBool(proofHasEmptyCalibration(state))) + ",";
  json += "\"distanceReadingStale\":" + String(jsonBool(proofDistanceReadingStale(state))) + ",";
  json += "\"canSetEmpty\":" + String(jsonBool(proofCanSetEmpty(state) && canSetDistance)) + ",";
  json += "\"canSetStart\":" + String(jsonBool(proofCanSetStart(state) && canSetDistance)) + ",";
  json += "\"canPause\":" + String(jsonBool(proofCanPause(state))) + ",";
  json += "\"canResume\":" + String(jsonBool(proofCanResume(state))) + ",";
  json += "\"canFinish\":" + String(jsonBool(proofCanFinish(state))) + ",";
  json += "\"canRebaseline\":" + String(jsonBool(proofCanRebaseline(state) && canSetDistance)) + ",";
  json += "\"outcomeFeedbackPending\":" + String(jsonBool(state.outcomeFeedbackPending)) + ",";
  json += "\"outcomeRecipe\":\"" + jsonEscape(state.outcomeRecipe) + "\",";
  json += "\"outcomeStage\":\"" + jsonEscape(state.outcomeStage) + "\",";
  // Diagnostic fields, not used by the UI: let an external check reconstruct and verify
  // overallProgressPercent()/rawOverallProgressPercent() by hand, even after a fold has
  // shifted the segment baseline and the simple "current vs starting height" math no
  // longer applies.
  json += "\"segmentBaselineDistanceMm\":" + String(state.segmentBaselineDistanceMm, 1) + ",";
  json += "\"completedProgressOffsetPercent\":" + String(state.completedProgressOffsetPercent, 1) + ",";
  json += "\"peakProgressPercent\":" + String(state.peakProgressPercent, 1) + ",";
  // Added for the shallow-dough noise investigation (2026-09-30) - lets a remote poll watch the
  // pre-confirm reading and deadband directly, without needing serial access to the device.
  json += "\"lastRawDistanceMm\":" + String(state.lastRawDistanceMm, 1) + ",";
  json += "\"instantRawProgressPercent\":" + String(instantRawProgressPercent(state), 1) + ",";
  json += "\"peakDeadbandPercent\":" + String(peakDeadbandPercent(state), 2) + ",";
  json += "\"peakConfirmMs\":" + String(peakConfirmMs(state)) + ",";
  json += "\"scalingTemperature\":" + String(state.scalingTemperatureF, 1) + ",";
  json += "\"riseStalled\":" + String(jsonBool(riseStalled(state))) + ",";
  json += "\"segmentElapsedSeconds\":" + String(currentSegmentElapsedSeconds(state)) + ",";
  json += "\"settlingActive\":" + String(jsonBool(state.settlingActive)) + ",";
  json += "\"settlingIsPostDisturbance\":" + String(jsonBool(state.settlingIsPostDisturbance)) + ",";
  json += "\"peakCandidateHeldMs\":" + String(state.peakCandidateSinceMillis == 0 ? 0 : millis() - state.peakCandidateSinceMillis);
  json += "}";

  return json;
}

String dashboardPage(const AppState& state) {
  String html = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Proof Monitor</title>
<style>)rawliteral";

  html += kDashboardCss;

  html += R"rawliteral(</style>
</head>
<body>
<div class="shell">
  <div class="panel">
    <div class="hero">
      <div class="eyebrow">Current Rise</div>
      <h1>Proof Monitor</h1>
      <div class="rise-row">
        <div class="rise-value" id="riseValue">)rawliteral";

  html += String(displayRisePercent(state), 0);

  html += R"rawliteral(%</div>
        <div class="status-pill" id="statusValue">)rawliteral";

  html += htmlEscape(statusText(state));

  html += R"rawliteral(</div>
      </div>
      <div class="hero-meta">
        <div class="meta-chip">
          <span class="meta-label">Elapsed</span>
          <span class="meta-value" id="elapsedValue">)rawliteral";

  html += htmlEscape(elapsedText(state));

  html += R"rawliteral(</span>
        </div>
        <div class="meta-chip">
          <span class="meta-label">Estimated remaining</span>
          <span class="meta-value" id="remainingValue">)rawliteral";

  html += htmlEscape(remainingTimeText(state));

  html += R"rawliteral(</span>
        </div>
        <div class="meta-chip">
          <span class="meta-label" id="temperatureLabel">Profile temperature</span>
          <span class="meta-value" id="temperatureValue">)rawliteral";

  html += proofTemperatureAvailable(state) ? String(state.temperatureF, 1) : String("Unavailable");

  html += R"rawliteral( &deg;F</span>
        </div>
        <div class="meta-chip">
          <span class="meta-label">Humidity</span>
          <span class="meta-value" id="humidityValue">)rawliteral";

  html += String(state.humidityPercent, 1);

  html += R"rawliteral(%</span>
        </div>
      </div>
    </div>

    <div class="proof-card">
      <div>
        <div class="eyebrow" id="proofCardEyebrow">)rawliteral";

  html += state.recipeConfigured ? "Current Proof" : "Last Bake";

  html += R"rawliteral(</div>
        <h2 class="proof-title" id="profileValue">)rawliteral";

  html += htmlEscape(state.selectedRecipe);
  if (state.recipeConfigured) {
    html += " (";
    html += htmlEscape(state.selectedStage);
    html += ")";
  }

  html += R"rawliteral(</h2>
        <div class="proof-meta" id="proofMetaValue">)rawliteral";

  if (state.recipeConfigured) {
    html += htmlEscape(state.selectedStage);
    html += " / Target ";
    html += proofTargetUnavailable(state) ? String("unavailable (temperature required)") : String(displayedTargetRisePercent(state), 0) + "%";
  } else {
    html += "Choose your bake or adjust the target before you start.";
  }

  html += R"rawliteral(</div>
        <div class="small" id="recipeLinkWrap")rawliteral";

  RecipePreset selectedPreset;
  const bool hasSelectedPreset = findRecipePreset(state.selectedRecipe, selectedPreset);
  const bool hasSourceUrl = hasSelectedPreset && selectedPreset.sourceUrl != nullptr;

  if (!hasSourceUrl) {
    html += " style=\"display:none\"";
  }

  html += R"rawliteral(>
          <a id="recipeLinkAnchor" href=")rawliteral";

  html += hasSourceUrl ? htmlEscape(selectedPreset.sourceUrl) : "#";

  html += R"rawliteral(" target="_blank" rel="noopener">)rawliteral";
  html += recipeUsesSourdoughJourneyTarget(state.selectedRecipe)
              ? "Sourdough Journey Dough Temping Guide &#8599;"
              : "Ingredients &amp; Mixing: King Arthur Recipe &#8599;";
  html += R"rawliteral(</a><br>
          <span id="recipeLinkCaption">)rawliteral";

  if (!hasSelectedPreset || selectedPreset.hasFinal) {
    html += "Follow the recipe for mixing and shaping. Use this monitor for both proofing stages.";
  } else if (selectedPreset.untrackedFinalNote != nullptr) {
    html += "Follow the recipe for mixing and shaping. Use this monitor for the bulk proofing stage, then follow the recipe for the final proof.";
  } else {
    html += "Follow the recipe for mixing and shaping. Use this monitor for the proofing stage.";
  }

  html += R"rawliteral(</span>
        </div>
      </div>
      <div class="target-badge" id="targetBadge")rawliteral";

  if (!state.recipeConfigured) {
    html += " style=\"display:none\"";
  }

  html += R"rawliteral(>
        <span class="small" id="stageValue">)rawliteral";

  html += htmlEscape(state.selectedStage);

  html += R"rawliteral(</span>
        <strong id="targetValue">)rawliteral";

  html += proofTargetUnavailable(state) ? String("Unavailable") : String(displayedTargetRisePercent(state), 0) + "%";

  html += R"rawliteral(</strong>
      </div>
    </div>

    <div class="guidance-card">
      <div class="guidance-block">
        <div class="eyebrow">Current Step</div>
        <div class="guidance-step" id="currentStepValue">)rawliteral";

  html += htmlEscape(currentStepTitle(state));

  html += R"rawliteral(</div>
      </div>
      <div class="guidance-block guidance-block-primary">
        <div class="eyebrow">What to do now</div>
        <div class="guidance-copy guidance-copy-primary" id="instructionValue">)rawliteral";

  html += htmlEscape(currentStepInstruction(state));

  html += R"rawliteral(</div>
        <div class="event-action" id="chooseProfileWrap" hidden)rawliteral";

  if (state.recipeConfigured) {
    html += " style=\"display:none\"";
  }

  html += R"rawliteral(>
          <button id="chooseProfileButton" onclick="openProfilePicker()">Choose Your Bake</button>
        </div>
        <div class="next-action" aria-live="polite">
          <div class="eyebrow">Recommended next action</div>
          <p id="nextActionPrompt">Checking the monitor…</p>
          <button id="nextActionButton" type="button" hidden>Continue</button>
        </div>
        <div class="event-action" id="openRecipeWrap" hidden)rawliteral";

  if (!(proofAwaitingDoughPrep(state) && hasSourceUrl)) {
    html += " style=\"display:none\"";
  }

  html += R"rawliteral(>
          <a id="openRecipeLink" class="button-like" href=")rawliteral";

  html += hasSourceUrl ? htmlEscape(selectedPreset.sourceUrl) : "#";

  html += R"rawliteral(" target="_blank" rel="noopener">Open Recipe or Guide &#8599;</a>
        </div>
        <div class="event-action" id="completeStepWrap" hidden)rawliteral";

  if (!proofCanCompleteEvent(state)) {
    html += " style=\"display:none\"";
  }

  html += R"rawliteral(>
          <button id="completeStepButton" onclick="sendAction('/complete-event')">Complete Step</button>
        </div>
      </div>
      <div class="guidance-block">
        <div class="eyebrow">Next Step</div>
        <div class="guidance-copy" id="nextStepValue">)rawliteral";

  const String upcomingStep = upcomingStepText(state);
  html += htmlEscape(upcomingStep.length() > 0 ? upcomingStep : "No further proof steps.");

  html += R"rawliteral(</div>
      </div>
    </div>

    <div class="callout" id="outcomeCard" )rawliteral";

  if (!state.outcomeFeedbackPending) {
    html += "style=\"display:none\"";
  }

  html += R"rawliteral(>
      <div class="eyebrow">Quick Feedback</div>
      <div id="outcomeText" style="margin-top:6px;"></div>
      <div class="actions" style="margin-top:12px;">
        <button class="secondary" onclick="rateOutcome('under')">Underproofed</button>
        <button onclick="rateOutcome('good')">Just Right</button>
        <button class="secondary" onclick="rateOutcome('over')">Overproofed</button>
        <button class="ghost" onclick="skipOutcome()">Skip</button>
      </div>
    </div>

    <div id="temperatureWarning" role="alert" class="action-feedback"></div>
    <details>
      <summary>Dough temperature probe</summary>
      <label style="display:flex;align-items:center;gap:10px">
        <input id="doughProbeEnabled" type="checkbox" style="width:auto" onchange="saveDoughProbe()">
        Use dough probe for profiles
      </label>
      <div class="hint">Off uses air temperature. On uses the probe inserted in the dough. Your choice is saved automatically.</div>
      <div id="doughProbeStatus" role="status" class="hint"></div>
      <div id="ambientTemperatureValue" class="hint"></div>
    </details>
    <details id="profileDetails" class="editor-details">
      <summary class="editor-summary">
        <div class="editor-summary-copy">
          <span class="editor-summary-title">Choose Your Bake</span>
          <span class="editor-summary-hint">Change bake, stage, or target</span>
        </div>
        <span class="editor-summary-icon" aria-hidden="true">▾</span>
      </summary>
      <div class="stack">
        <div class="small">These are suggested starting points. Adjust based on your dough and results.</div>
        <label>Category
          <select id="categorySelect" onchange="populateProfiles()"></select>
        </label>
        <label>Bake Type
          <select id="profileSelect" onchange="updatePresetTarget()"></select>
        </label>
        <label>Proof Stage
          <select id="stageSelect" onchange="updatePresetTarget()">
            <option value="Bulk">Bulk rise</option>
            <option value="Final">Final rise</option>
          </select>
        </label>
        <label id="targetInputWrap"><span id="targetInputLabel">Target Rise (%)</span>
          <input id="targetInput" oninput="updateJourneyTargetUi()" type="number" min="10" max="200" value=")rawliteral";

  html += String(state.targetRisePercent, 0);

  html += R"rawliteral(">
        </label>
        <div id="journeyTargetHelp" class="small" role="status"></div>
        <button id="setBakeButton" onclick="applyProfileTarget()">Set This Bake</button>
      </div>
    </details>

    <section class="control-group" aria-labelledby="setupHeading">
      <h2 id="setupHeading">Container &amp; starting height</h2>
      <div class="hint" id="emptySetpointValue" role="status"></div>
      <div class="actions">
      <button id="keepEmptyButton" class="secondary" hidden onclick="keepEmptySetpoint()">Keep Current Setpoint</button>
      <button id="setEmptyButton" class="secondary" onclick="sendAction('/set-empty')">Set Empty Setup</button>
      <button id="setStartButton" onclick="sendAction('/set-start')">Set Starting Dough Height</button>
      </div>
      <div class="action-feedback" id="setEmptyFeedback">Set this before measuring dough rise in a new setup.</div>
      <div class="action-feedback" id="setStartFeedback"></div>
    </section>

    <section class="control-group" aria-labelledby="monitorHeading">
      <h2 id="monitorHeading">Monitoring</h2>
      <div class="actions">
      <button id="pauseButton" class="secondary" onclick="sendAction('/pause-proof')">Pause Monitoring</button>
      <button id="resumeButton" class="ghost" onclick="sendAction('/resume-proof')">Resume Monitoring</button>
      <button id="finishButton" onclick="sendAction('/finish-proof')">Finish Proof</button>
      </div>
      <p class="hint">Pause before lifting the lid. Resume after replacing it, then complete the fold step or re-baseline after an unscheduled check.</p>
    </section>

    <details>
      <summary>Adjust baseline after lid off</summary>
      <p class="hint">For an unscheduled check or repositioning, resume monitoring and capture a new baseline here.</p>
      <button id="rebaselineButton" class="secondary" onclick="sendAction('/rebaseline')">Re-baseline After Lid Off</button>
      <div class="action-feedback" id="rebaselineFeedback"></div>
    </details>

    <details>
      <summary>Start over</summary>
      <p class="hint">Clear this proof's progress and return to choosing a bake.</p>
      <button id="resetProofButton" class="danger" onclick="sendAction('/reset-proof')">Start New Proof</button>
    </details>

    <details>
      <summary>Measurements &amp; sensor details</summary>
      <div class="rows">
        <div class="row"><span class="label">Distance</span><span class="value" id="distanceValue">)rawliteral";

  html += String(state.smoothedDistanceMm, 1);

  html += R"rawliteral( mm</span></div>
        <div class="row"><span class="label">Current dough height</span><span class="value" id="currentHeightValue">)rawliteral";

  html += String(currentDoughHeightMm(state), 1);

  html += R"rawliteral( mm</span></div>
        <div class="row"><span class="label">Starting dough height</span><span class="value" id="startingHeightValue">)rawliteral";

  html += String(startingDoughHeightMm(state), 1);

  html += R"rawliteral( mm</span></div>
        <div class="row"><span class="label">Phone alert</span><span class="value" id="phoneAlertValue">)rawliteral";

  html += phoneAlertText(state);

  html += R"rawliteral(</span></div>
      </div>
    </details>

    <details>
      <summary>Phone Alerts</summary>
      <div class="small">Subscribe to this topic in the ntfy app to get fold reminders and Ready to Shape or Ready to Bake alerts on your phone.</div>
      <div class="topic" id="topicText">)rawliteral";

  html += htmlEscape(state.ntfyTopic);

  html += R"rawliteral(</div>
      <div class="actions">
        <button onclick="copyTopic()">Copy Alert Topic</button>
        <button class="secondary" onclick="sendAction('/test-ntfy')">Send Test Phone Alert</button>
      </div>
      <div class="hint" id="copyNote">
        Install the <strong>ntfy</strong> app, then subscribe to the topic above.<br>
        You can also open <a href=")rawliteral";

  html += R"rawliteral(https://ntfy.sh/)rawliteral";
  html += htmlEscape(state.ntfyTopic);

  html += R"rawliteral(" target="_blank">this topic page</a>.<br>
        The topic is randomly generated and stored only on this ESP32.
      </div>
      <button class="secondary" onclick="sendAction('/new-ntfy-topic')">Generate New Alert Topic</button>
    </details>

    <details>
      <summary>Home Assistant</summary>
      <div class="small">Connect to the MQTT broker used by Home Assistant. Entities appear automatically through MQTT discovery.</div>
      <label>MQTT broker address
        <input id="mqttHost" placeholder="192.168.1.10" value=")rawliteral";

  html += htmlEscape(state.mqttHost);

  html += R"rawliteral(">
      </label>
      <label>MQTT port
        <input id="mqttPort" type="number" min="1" max="65535" value=")rawliteral";

  html += String(state.mqttPort);

  html += R"rawliteral(">
      </label>
      <label>MQTT username
        <input id="mqttUser" value=")rawliteral";

  html += htmlEscape(state.mqttUsername);

  html += R"rawliteral(">
      </label>
      <label>MQTT password
        <input id="mqttPass" type="password" placeholder="Blank keeps password only for unchanged broker, port, and username">
      </label>
      <button onclick="saveHomeAssistant()">Save and Restart</button>
      <div class="hint">Clear the broker address to disable Home Assistant publishing.</div>
    </details>

    <details>
      <summary>Advanced</summary>
      <div class="small">Developer / testing</div>
      <button class="secondary" onclick="sendAction('/use-calibration-profile')">Use Calibration Test Profile</button>
      <button class="secondary" onclick="sendAction('/reset-learned-targets')">Reset Learned Targets</button>
      <button class="secondary" onclick="sendAction('/reset-setup')">Reset Wi-Fi Setup</button>
    </details>

    <div class="hint">
      Open this page at <strong>http://proofmonitor.local</strong>.<br>
      Live readings update every 15 seconds without refreshing the page.
    </div>
  </div>
</div>
<script>
window.PROOF_MONITOR_BOOT = )rawliteral";

  html += liveDataJson(state);

  html += R"rawliteral(;
window.PROOF_MONITOR_PRESETS = )rawliteral";

  html += proofProfilesJson();

  html += R"rawliteral(;
</script>
<script>)rawliteral";

  html += "window.PROOF_MONITOR_TOKEN = \"" + gRequestToken + "\";\n";
  html += kDashboardJs;

  html += R"rawliteral(</script>
</body>
</html>
)rawliteral";

  return html;
}

String setupPage(const AppState& state) {
  String html = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Proof Monitor Setup</title>
<style>)rawliteral";

  html += kSetupCss;

  html += R"rawliteral(</style>
</head>
<body>
<div class="shell">
  <div class="panel">
    <div class="eyebrow">First-Time Setup</div>
    <h1>Connect Your Proof Monitor</h1>
    <p class="note">Join your home Wi-Fi, then subscribe to this monitor's ntfy topic for phone alerts.</p>

    <label>Choose home Wi-Fi
      <select id="ssidSelect" onchange="document.getElementById('ssidManual').value=this.value">)rawliteral";

  html += wifiOptionsHtml(state);

  html += R"rawliteral(</select>
    </label>

    <label>Or type Wi-Fi name manually
      <input id="ssidManual" value=")rawliteral";

  html += htmlEscape(state.wifiSsid);

  html += R"rawliteral(">
    </label>

    <label>Home Wi-Fi password
      <input id="pass" type="password" placeholder="Leave blank to keep existing password">
    </label>

    <h2>Home Assistant (optional)</h2>
    <p class="note">Enter the MQTT broker used by Home Assistant to enable automatic discovery.</p>
    <label>MQTT broker address
      <input id="mqttHost" placeholder="192.168.1.10" value=")rawliteral";

  html += htmlEscape(state.mqttHost);

  html += R"rawliteral(">
    </label>
    <label>MQTT port
      <input id="mqttPort" type="number" min="1" max="65535" value=")rawliteral";

  html += String(state.mqttPort);

  html += R"rawliteral(">
    </label>
    <label>MQTT username
      <input id="mqttUser" value=")rawliteral";

  html += htmlEscape(state.mqttUsername);

  html += R"rawliteral(">
    </label>
    <label>MQTT password
      <input id="mqttPass" type="password" placeholder="Blank keeps password only for unchanged broker, port, and username">
    </label>
    <label>Phone alert topic</label>
    <div class="topic" id="topicText">)rawliteral";

  html += htmlEscape(state.ntfyTopic);

  html += R"rawliteral(</div>

    <button onclick="copyTopic()">Copy Alert Topic</button>

    <div class="note" id="copyNote">
      Install the <strong>ntfy</strong> app, then subscribe to the topic above.<br>
      You can also open <a href="https://ntfy.sh/)rawliteral";

  html += htmlEscape(state.ntfyTopic);

  html += R"rawliteral(" target="_blank">this topic page</a>.<br>
      The topic is randomly generated and stored only on this ESP32.
    </div>

    <button onclick="saveConfig()">Save and Restart</button>
    <button class="secondary" onclick="sendAction('/new-ntfy-topic')">Generate New Alert Topic</button>
    <button class="secondary" onclick="location.reload()">Rescan Wi-Fi Networks</button>
  </div>
</div>
<script>)rawliteral";

  html += "window.PROOF_MONITOR_TOKEN = \"" + gRequestToken + "\";\n";
  html += kSetupJs;

  html += R"rawliteral(</script>
</body>
</html>
)rawliteral";

  return html;
}

void handleRoot() {
  if (gState->setupMode) {
    gServer->send(200, "text/html; charset=utf-8", setupPage(*gState));
  } else {
    gServer->send(200, "text/html; charset=utf-8", dashboardPage(*gState));
  }
}

void handleData() {
  gServer->send(200, "application/json", liveDataJson(*gState));
}

bool saveSubmittedHomeAssistantConfig() {
  if (!saveHomeAssistantConfig(*gPrefs, *gState, gServer->arg("mqttHost"),
                              static_cast<uint16_t>(gServer->arg("mqttPort").toInt()),
                              gServer->arg("mqttUser"), gServer->arg("mqttPass"))) {
    gServer->send(400, "text/plain", "Enter the MQTT password again when changing the broker address, port, or username. Clear the broker address to disable MQTT and erase its credentials.");
    return false;
  }
  return true;
}

void handleSaveConfig() {
  if (!gState->setupMode) {
    gServer->send(403, "text/plain", "Wi-Fi settings can only be changed in setup mode.");
    return;
  }
  if (!saveSubmittedHomeAssistantConfig()) return;
  saveWifiConfig(*gPrefs, *gState, gServer->arg("ssid"), gServer->arg("pass"));
  ensureNtfyTopic(*gPrefs, *gState);
  gServer->send(200, "text/plain", "OK");
  scheduleRestart(*gState);
}

void handleSaveHomeAssistant() {
  if (!saveSubmittedHomeAssistantConfig()) return;
  gServer->send(200, "text/plain", "OK");
  scheduleRestart(*gState);
}

void handleSetDoughProbe() {
  const String enabled = gServer->arg("enabled");
  if (enabled != "true" && enabled != "false") {
    gServer->send(400, "text/plain", "Choose whether to enable the dough probe.");
    return;
  }
  setDoughProbeEnabled(*gState, enabled == "true");
  readSensors(*gState);
  persistState();
  gServer->send(200, "text/plain", "OK");
}

void handleNewNtfyTopic() {
  gState->ntfyTopic = generateNtfyTopic();
  gPrefs->putString("ntfy", gState->ntfyTopic);
  gState->targetNotified = false;
  persistState();
  gServer->send(200, "text/plain", "OK");
}

void handleSetProfileTarget() {
  const String requestedProfile = normalizeProfileName(gServer->hasArg("profile") ? gServer->arg("profile") :
      (gServer->hasArg("recipe") ? gServer->arg("recipe") : gState->selectedRecipe));
  if (recipeUsesSourdoughJourneyTarget(requestedProfile) && !proofTemperatureAvailable(*gState)) {
    gServer->send(409, "text/plain", "Sourdough Journey Bulk requires a working temperature sensor and a current temperature reading. Check the sensor or choose another bake.");
    return;
  }
  const String previousProfile = gState->selectedRecipe;
  const String previousStage = gState->selectedStage;

  if (gServer->hasArg("profile")) gState->selectedRecipe = normalizeProfileName(gServer->arg("profile"));
  else if (gServer->hasArg("recipe")) gState->selectedRecipe = normalizeProfileName(gServer->arg("recipe"));
  if (gServer->hasArg("stage")) {
    const String stageArg = gServer->arg("stage");
    if (stageArg == "Bulk" || stageArg == "Final") gState->selectedStage = stageArg;
  }

  if (gServer->hasArg("target")) {
    gState->targetRisePercent = gServer->arg("target").toFloat();
    if (gState->targetRisePercent < 10.0f) gState->targetRisePercent = 10.0f;
    if (gState->targetRisePercent > 200.0f) gState->targetRisePercent = 200.0f;
  }

  RecipePreset preset;
  if (!findRecipePreset(gState->selectedRecipe, preset)) {
    gState->selectedRecipe = "Custom";
  }

  gState->recipeConfigured = true;
  gState->targetNotified = false;
  gState->awaitingFinalProofStart = false;
  if (stageChangeNeedsEmptyReset(previousProfile, previousStage, gState->selectedRecipe, gState->selectedStage)) {
    clearActiveProofRunForStage(*gState);
  }
  resetFermentationEventState(*gState);
  // A rating for whatever was pending before this bake was chosen isn't useful feedback this
  // far removed from it, and the recipe/stage it would have nudged gets another chance later.
  clearAllPendingOutcomes(*gState);
  reconcileProofStateWithTarget();
  persistState();
  gServer->send(200, "text/plain", "OK");
}

void handleUseCalibrationProfile() {
  const RecipePreset& preset = calibrationTestPreset();
  gState->selectedRecipe = preset.name;
  gState->selectedStage = "Bulk";
  gState->targetRisePercent = preset.bulk;
  gState->recipeConfigured = true;
  gState->targetNotified = false;
  gState->awaitingFinalProofStart = false;
  resetFermentationEventState(*gState);
  reconcileProofStateWithTarget();
  persistState();
  gServer->send(200, "text/plain", "OK");
}

void handleSetEmpty() {
  if (!proofCanSetEmpty(*gState)) {
    gServer->send(409, "text/plain", "Proof is paused or finished.");
    return;
  }

  float capturedDistanceMm = 0.0f;
  if (!captureStableDistanceMm(*gState, capturedDistanceMm)) {
    gServer->send(409, "text/plain", "Could not capture a stable distance reading.");
    return;
  }

  gState->emptyDistanceMm = capturedDistanceMm;
  persistState();
  sendNtfyNotification(*gState, "Empty Setup Captured",
                        "Add your dough, replace the lid, and let it settle a moment "
                        "before pressing Set Starting Dough Height.");
  gServer->send(200, "text/plain", "OK");
}

void handleSetStart() {
  if (proofTemperatureRequiredAndMissing(*gState)) {
    gServer->send(409, "text/plain", "Restore the temperature reading before starting Sourdough Journey Bulk.");
    return;
  }
  if (!proofCanSetStart(*gState)) {
    const char* message = proofHasEmptyCalibration(*gState) ? "Proof is paused or finished." : "Set empty setup first.";
    gServer->send(409, "text/plain", message);
    return;
  }

  float capturedDistanceMm = 0.0f;
  if (!captureStableDistanceMm(*gState, capturedDistanceMm)) {
    gServer->send(409, "text/plain", "Could not capture a stable distance reading.");
    return;
  }

  startProof(*gState);
  persistState();
  gServer->send(200, "text/plain", "OK");
}

void handlePauseProof() {
  pauseProof(*gState);
  persistState();
  gServer->send(200, "text/plain", "OK");
}

void handleResumeProof() {
  resumeProof(*gState);
  persistState();
  gServer->send(200, "text/plain", "OK");
}

void handleFinishProof() {
  finishProof(*gState);
  persistState();
  gServer->send(200, "text/plain", "OK");
}

void handleCompleteEvent() {
  if (!proofCanCompleteEvent(*gState)) {
    gServer->send(409, "text/plain", "No handling step is ready.");
    return;
  }

  float capturedDistanceMm = 0.0f;
  if (!captureStableDistanceMm(*gState, capturedDistanceMm)) {
    gServer->send(409, "text/plain", "Could not capture a stable distance reading.");
    return;
  }

  completeCurrentEvent(*gState);
  persistState();
  gServer->send(200, "text/plain", "OK");
}

void handleRebaseline() {
  if (!proofCanRebaseline(*gState)) {
    gServer->send(409, "text/plain", "Nothing to re-baseline right now.");
    return;
  }

  float capturedDistanceMm = 0.0f;
  if (!captureStableDistanceMm(*gState, capturedDistanceMm)) {
    gServer->send(409, "text/plain", "Could not capture a stable distance reading.");
    return;
  }

  rebaselineProof(*gState);
  persistState();
  gServer->send(200, "text/plain", "OK");
}

void handleRateOutcome() {
  if (!gState->outcomeFeedbackPending) {
    gServer->send(409, "text/plain", "No outcome is pending.");
    return;
  }

  const String rating = gServer->arg("rating");
  OutcomeRating parsed;
  if (rating == "under") {
    parsed = OutcomeRating::Underproofed;
  } else if (rating == "good") {
    parsed = OutcomeRating::JustRight;
  } else if (rating == "over") {
    parsed = OutcomeRating::Overproofed;
  } else {
    gServer->send(400, "text/plain", "Unknown rating.");
    return;
  }

  RecipePreset preset;
  const bool isBulk = gState->outcomeStage == "Bulk";
  uint8_t shippedDefault = 75;
  if (findRecipePreset(gState->outcomeRecipe, preset)) {
    shippedDefault = isBulk ? preset.bulk : preset.final;
  }

  recordOutcome(gState->outcomeRecipe, gState->outcomeStage, shippedDefault, parsed);

  advanceOutcomeQueue(*gState);
  persistState();
  gServer->send(200, "text/plain", "OK");
}

void handleSkipOutcome() {
  if (!gState->outcomeFeedbackPending) {
    gServer->send(409, "text/plain", "No outcome is pending.");
    return;
  }

  advanceOutcomeQueue(*gState);
  persistState();
  gServer->send(200, "text/plain", "OK");
}

void handleResetLearnedTargets() {
  resetLearnedTargets();
  gServer->send(200, "text/plain", "OK");
}

void handleResetProof() {
  startNewProof(*gState);
  persistState();
  gServer->send(200, "text/plain", "OK");
}

void handleResetSetup() {
  resetWifiConfig(*gPrefs, *gState);
  gServer->send(200, "text/plain", "OK");
  scheduleRestart(*gState);
}

void handleTestNtfy() {
  const bool sent = sendNtfyNotification(*gState, "Proof Monitor test alert.");
  gServer->send(sent ? 200 : 500, "text/plain", sent ? "OK" : "FAILED");
}
}  // namespace

void configureWebServer(WebServer& server, Preferences& prefs, AppState& state) {
  gServer = &server;
  gPrefs = &prefs;
  gState = &state;

  gAdminPassword = prefs.getString("adminPass", "");
  if (gAdminPassword.isEmpty()) {
    gAdminPassword = randomSecret();
    prefs.putString("adminPass", gAdminPassword);
  }
  gRequestToken = randomSecret();
  Serial.println("Admin settings username: admin");
  Serial.print("Admin settings password (keep private): ");
  Serial.println(gAdminPassword);

  const char* headers[] = {"X-Proof-Token"};
  server.collectHeaders(headers, 1);
  auto registerRoute = [&server](const char* path, HTTPMethod method, void (*handler)(), bool requiresAdmin = false) {
    server.on(path, method, [handler, requiresAdmin]() {
      if (authorizeRequest(requiresAdmin)) handler();
    });
  };

  registerRoute("/", HTTP_GET, handleRoot);
  registerRoute("/data", HTTP_GET, handleData);
  registerRoute("/set-dough-probe", HTTP_POST, handleSetDoughProbe);
  registerRoute("/save-config", HTTP_POST, handleSaveConfig, true);
  registerRoute("/new-ntfy-topic", HTTP_POST, handleNewNtfyTopic, true);
  registerRoute("/save-home-assistant", HTTP_POST, handleSaveHomeAssistant, true);
  registerRoute("/set-profile-target", HTTP_POST, handleSetProfileTarget);
  registerRoute("/set-recipe-target", HTTP_POST, handleSetProfileTarget);
  registerRoute("/set-empty", HTTP_POST, handleSetEmpty);
  registerRoute("/set-start", HTTP_POST, handleSetStart);
  registerRoute("/pause-proof", HTTP_POST, handlePauseProof);
  registerRoute("/resume-proof", HTTP_POST, handleResumeProof);
  registerRoute("/finish-proof", HTTP_POST, handleFinishProof);
  registerRoute("/complete-event", HTTP_POST, handleCompleteEvent);
  registerRoute("/rebaseline", HTTP_POST, handleRebaseline);
  registerRoute("/rate-outcome", HTTP_POST, handleRateOutcome);
  registerRoute("/skip-outcome", HTTP_POST, handleSkipOutcome);
  registerRoute("/reset-learned-targets", HTTP_POST, handleResetLearnedTargets);
  registerRoute("/reset-proof", HTTP_POST, handleResetProof);
  registerRoute("/use-calibration-profile", HTTP_POST, handleUseCalibrationProfile);
  registerRoute("/reset-setup", HTTP_POST, handleResetSetup, true);
  registerRoute("/test-ntfy", HTTP_POST, handleTestNtfy);
}
