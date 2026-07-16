#include <Arduino.h>
#include <M5PM1.h>
#include <Preferences.h>
#include <Wire.h>
#include <esp_heap_caps.h>

#include "ble_reconnect_policy.h"
#include "buttons.h"
#include "camera_identity.h"
#include "camera_profile_store.h"
#include "config.h"
#include "app/AppController.h"
#include "core/AppConfig.h"
#include "core/Logger.h"
#include "display.h"
#include "gr_api.h"
#include "gr_wifi.h"
#include "jpeg_decoder.h"
#include "mjpeg_stream.h"
#include "pairing_code_input.h"
#include "ricoh_ble_client.h"
#include "services/BleCameraService.h"
#include "services/CameraPowerPolicy.h"
#include "services/PreviewFrameBuffer.h"
#include "services/WifiPreviewService.h"
#include "supervisor/SystemSupervisor.h"
#include "ui/ButtonInput.h"

namespace {

GrWifi grWifi;
GrApi grApi;
MjpegStream mjpeg;
DisplayUi ui;
Buttons buttons;
JpegDecoder decoder;
CameraProfileStore profileStore;
CameraProfile cameraProfile;
RicohBleClient ricohBle;
rvf::BleCameraService bleCamera(ricohBle);
M5PM1 stickPower;
rvf::CameraPowerPolicy cameraPowerPolicy;
rvf::WifiPreviewService wifiPreview(grWifi, grApi, mjpeg);
rvf::PreviewFrameBuffer previewFrameBuffer;
rvf::SystemSupervisor systemSupervisor;
using CameraFlowState = rvf::AppState;
rvf::AppController appController(CameraFlowState::BleScan);
uint8_t* frameBuffer = nullptr;
uint8_t streamReadBuffer[rvf::AppConfig::Buffer::kStreamReadBufferSize];
CameraProps cameraProps;
CameraProps pendingCameraProps;
RicohBleWifiCredentials pendingFreshWifiCredentials;

bool liveviewEnabled = true;
uint32_t lastFrameAt = 0;
uint32_t lastLiveViewActivityAt = 0;
uint32_t lastStatusAt = 0;
uint32_t powerButtonLastPollAt = 0;
uint32_t powerButtonPressedSince = 0;
bool powerButtonHoldReported = false;
bool stickPowerReady = false;
uint32_t lastCameraRecoveryAt = 0;
bool cameraRecoveryInProgress = false;
bool setupCameraFlowActive = false;
bool key2PairingResetRequested = false;
bool cameraAutoWakeBlocked = false;
uint32_t cameraAutoWakeCooldownUntil = 0;
int cameraAutoWakeDisconnectReason = 0;
uint32_t cameraPowerProbeBackoffUntil = 0;
bool cameraManualWakeOverride = false;
RicohCameraPowerState cameraPowerState = RicohCameraPowerState::Unknown;
RicohCameraOperationMode cameraOperationMode = RicohCameraOperationMode::Unknown;
uint32_t lastPropsAt = 0;
uint32_t decodedFrames = 0;
uint32_t lastShutterButtonDetectedAt = 0;
uint32_t lastShutterButtonPollGapMs = 0;
String lastFocusActionError;
uint32_t fpsWindowStart = 0;
uint32_t fpsWindowFrames = 0;
float currentFps = 0.0f;
uint32_t lastStatusDrawAt = 0;
int32_t stickBatteryLevel = -1;
uint32_t lastStickBatteryReadAt = 0;
String lastStatusLine1;
String lastStatusLine2;
String lastStatusLine3;
String lastStatusLine4;
bool wifiCacheRefreshPending = false;
uint32_t wifiCacheRefreshAfter = 0;
#ifdef RICOH_ENABLE_INTERACTIVE_PAIRING
String pairingDigits;
PairingCodeInput pairingCodeInput;
bool pairingPromptShown = false;
#endif

constexpr uint32_t STATUS_MIN_REDRAW_MS = 1500;
constexpr uint32_t STICK_BATTERY_REFRESH_MS = 60000;
constexpr bool DRAW_LIVE_OVERLAY = true;
#ifdef RICOH_CAMERA_PROFILE_RUNTIME
constexpr uint32_t CAMERA_SELECTOR_IDLE_TIMEOUT_MS = 120000;
constexpr uint32_t CAMERA_SELECTOR_HOLD_MS = 900;
constexpr const char* CAMERA_SELECTOR_NAMESPACE = "ricoh_select";
constexpr const char* CAMERA_SELECTOR_KEY = "generation";
#endif

void requestManualCameraWake(const char* source);
void resetBlePairingFromKey2();
void shutdownStickS3();
rvf::AppFlowActions makeAppFlowActions();

bool beginStickPower() {
  const int8_t sda = M5.getPin(m5::pin_name_t::in_i2c_sda);
  const int8_t scl = M5.getPin(m5::pin_name_t::in_i2c_scl);
  const m5pm1_err_t err = stickPower.begin(&Wire, M5PM1_DEFAULT_ADDR, sda, scl, M5PM1_I2C_FREQ_100K);
  stickPowerReady = (err == M5PM1_OK);
  if (!stickPowerReady) {
    LOGW("POWER", "Power: M5PM1 begin failed err=%d; fallback to M5Unified power API", static_cast<int>(err));
    return false;
  }

  stickPower.setDoubleOffDisable(false);
  stickPower.btnSetConfig(M5PM1_BTN_TYPE_DOUBLE, M5PM1_BTN_DOUBLE_CLICK_DELAY_500MS);

  bool pressed = false;
  stickPower.btnGetState(&pressed);
  LOGLINE_I("POWER", "Power: M5PM1 ready");
  return true;
}

bool isStickPowerButtonPressed() {
  if (stickPowerReady) {
    bool pressed = false;
    const m5pm1_err_t err = stickPower.btnGetState(&pressed);
    if (err == M5PM1_OK) {
      return pressed;
    }

    // A failed M5PM1 I2C transaction can block for about a second. Retrying it
    // on every loop starves the 2 KB LiveView reads and prevents the first JPEG
    // frame from completing. Keep the M5Unified button/power-off fallback, but
    // stop polling the unhealthy I2C path until the next reboot.
    stickPowerReady = false;
    LOGW("POWER",
         "Power: M5PM1 button read failed err=%d; disabling M5PM1 polling and using M5Unified",
         static_cast<int>(err));
  }
  return M5.BtnPWR.isPressed();
}

bool pollStickPowerHold() {
  const uint32_t now = millis();
  if ((now - powerButtonLastPollAt) < POWER_BUTTON_POLL_MS) {
    return false;
  }
  powerButtonLastPollAt = now;

  const bool pressed = isStickPowerButtonPressed();
  if (!pressed) {
    powerButtonPressedSince = 0;
    powerButtonHoldReported = false;
    return false;
  }

  if (powerButtonPressedSince == 0) {
    powerButtonPressedSince = now;
  }
  if (!powerButtonHoldReported && (now - powerButtonPressedSince) >= POWER_BUTTON_HOLD_MS) {
    powerButtonHoldReported = true;
    return true;
  }
  return false;
}

const char* cameraPowerStateName(RicohCameraPowerState state) {
  switch (state) {
    case RicohCameraPowerState::On:
      return "ON";
    case RicohCameraPowerState::OffOrShuttingDown:
      return "OFF";
    case RicohCameraPowerState::Unknown:
      return "UNKNOWN";
  }
  return "UNKNOWN";
}

const char* cameraOperationModeName(RicohCameraOperationMode mode) {
  switch (mode) {
    case RicohCameraOperationMode::Capture:
      return "CAPTURE";
    case RicohCameraOperationMode::Playback:
      return "PLAYBACK";
    case RicohCameraOperationMode::BleStartup:
      return "BLE_STARTUP";
    case RicohCameraOperationMode::Other:
      return "OTHER";
    case RicohCameraOperationMode::PowerOffTransfer:
      return "POWER_OFF_TRANSFER";
    case RicohCameraOperationMode::Unknown:
      return "UNKNOWN";
  }
  return "UNKNOWN";
}

bool isCameraStandbyOperationMode(RicohCameraOperationMode mode) {
  if (mode == RicohCameraOperationMode::BleStartup ||
      mode == RicohCameraOperationMode::PowerOffTransfer) {
    return true;
  }
  // GR III Ver.2.00 reports Other (3) during its verified normal power-off
  // transition. Do not start Wi-Fi from this transitional/unsupported mode.
  return activeRicohProtocolProfile().generation == RicohCameraGeneration::Gr3 &&
         mode == RicohCameraOperationMode::Other;
}

rvf::CameraPowerStatus toPolicyPowerStatus(RicohCameraPowerState state) {
  switch (state) {
    case RicohCameraPowerState::On:
      return rvf::CameraPowerStatus::On;
    case RicohCameraPowerState::OffOrShuttingDown:
      return rvf::CameraPowerStatus::Off;
    case RicohCameraPowerState::Unknown:
      return rvf::CameraPowerStatus::Unknown;
  }
  return rvf::CameraPowerStatus::Unknown;
}

rvf::CameraOperationStatus toPolicyOperationStatus(RicohCameraOperationMode mode) {
  if (isCameraStandbyOperationMode(mode)) {
    return rvf::CameraOperationStatus::Standby;
  }
  if (mode == RicohCameraOperationMode::Unknown) {
    return rvf::CameraOperationStatus::Unknown;
  }
  return rvf::CameraOperationStatus::Ready;
}

void setCameraFlowState(CameraFlowState state, const char* reason) {
  appController.transitionTo(state, reason, millis());
}

void showStatusIfChanged(const String& line1,
                         const String& line2 = String(),
                         const String& line3 = String(),
                         const String& line4 = String(),
                         bool force = false) {
  const uint32_t now = millis();
  const bool changed = force ||
                       line1 != lastStatusLine1 ||
                       line2 != lastStatusLine2 ||
                       line3 != lastStatusLine3 ||
                       line4 != lastStatusLine4;
  if (!changed) {
    return;
  }
  if (!force && (now - lastStatusDrawAt) < STATUS_MIN_REDRAW_MS) {
    return;
  }

  ui.showStatus(line1, line2, line3, line4);
  lastStatusLine1 = line1;
  lastStatusLine2 = line2;
  lastStatusLine3 = line3;
  lastStatusLine4 = line4;
  lastStatusDrawAt = now;
}

void waitForSerialConsole() {
  const uint32_t startMs = millis();
  while (!Serial && (millis() - startMs) < rvf::AppConfig::SerialPort::kBootWaitMs) {
    delay(10);
  }
  Serial.setDebugOutput(false);
  Serial.println();
  LOGI("BOOT", "%s", rvf::AppConfig::Ui::kBanner);
}

void refreshStickBatteryLevelIfDue(bool force = false) {
  const uint32_t now = millis();
  if (!force && lastStickBatteryReadAt != 0 &&
      (now - lastStickBatteryReadAt) < STICK_BATTERY_REFRESH_MS) {
    return;
  }
  lastStickBatteryReadAt = now;

  const int32_t level = M5.Power.getBatteryLevel();
  if (level < 0 || level > 100) {
    if (stickBatteryLevel < 0) {
      ui.setStickBatteryLevel(-1);
    }
    Serial.printf("Stick battery: read unavailable value=%ld\n", static_cast<long>(level));
    return;
  }
  if (level != stickBatteryLevel) {
    Serial.printf("Stick battery: level=%ld%%\n", static_cast<long>(level));
    lastStatusLine1 = String();
    lastStatusDrawAt = 0;
  }
  stickBatteryLevel = level;
  ui.setStickBatteryLevel(level);
}

#ifdef RICOH_CAMERA_PROFILE_RUNTIME
bool loadRememberedCameraGeneration(RicohCameraGeneration& generation) {
  Preferences prefs;
  if (!prefs.begin(CAMERA_SELECTOR_NAMESPACE, true)) {
    return false;
  }
  const uint8_t raw = prefs.getUChar(CAMERA_SELECTOR_KEY, 0xFF);
  prefs.end();
  if (raw > static_cast<uint8_t>(RicohCameraGeneration::Gr4)) {
    return false;
  }
  generation = static_cast<RicohCameraGeneration>(raw);
  return true;
}

bool saveRememberedCameraGeneration(RicohCameraGeneration generation) {
  Preferences prefs;
  if (!prefs.begin(CAMERA_SELECTOR_NAMESPACE, false)) {
    return false;
  }
  const size_t written = prefs.putUChar(CAMERA_SELECTOR_KEY, static_cast<uint8_t>(generation));
  prefs.end();
  return written == sizeof(uint8_t);
}

RicohCameraGeneration chooseCameraGenerationAtBoot() {
  RicohCameraGeneration selected = defaultRicohCameraGeneration();
  const bool rememberedChoice = loadRememberedCameraGeneration(selected);
  uint32_t powerOffAt = millis() + CAMERA_SELECTOR_IDLE_TIMEOUT_MS;
  uint32_t pressedSince = 0;
  bool wasPressed = M5.BtnA.isPressed();
  uint8_t lastSecondsRemaining = 0xFF;

  while (true) {
    M5.update();
    refreshStickBatteryLevelIfDue();
    const uint32_t now = millis();
    const bool pressed = M5.BtnA.isPressed();

    if (pressed && !wasPressed) {
      pressedSince = now;
      powerOffAt = now + CAMERA_SELECTOR_IDLE_TIMEOUT_MS;
      lastSecondsRemaining = 0xFF;
    } else if (pressed && pressedSince != 0 && (now - pressedSince) >= CAMERA_SELECTOR_HOLD_MS) {
      break;
    } else if (!pressed && wasPressed) {
      if (pressedSince != 0 && (now - pressedSince) < CAMERA_SELECTOR_HOLD_MS) {
        selected = selected == RicohCameraGeneration::Gr3
                       ? RicohCameraGeneration::Gr4
                       : RicohCameraGeneration::Gr3;
        powerOffAt = now + CAMERA_SELECTOR_IDLE_TIMEOUT_MS;
        lastSecondsRemaining = 0xFF;
      }
      pressedSince = 0;
    }
    wasPressed = pressed;

    if (static_cast<int32_t>(now - powerOffAt) >= 0) {
      Serial.println("Protocol selector: idle timeout; powering off");
      shutdownStickS3();
    }
    const uint8_t secondsRemaining = static_cast<uint8_t>((powerOffAt - now + 999) / 1000);
    if (secondsRemaining != lastSecondsRemaining) {
      ui.showCameraSelector(selected == RicohCameraGeneration::Gr3,
                            secondsRemaining,
                            rememberedChoice);
      lastSecondsRemaining = secondsRemaining;
    }
    delay(10);
    yield();
  }

  while (M5.BtnA.isPressed()) {
    M5.update();
    delay(10);
  }
  selectRicohProtocolProfile(selected);
  const bool saved = saveRememberedCameraGeneration(selected);
  Serial.printf("Protocol selector: selected=%s remembered=%d saved=%d\n",
                activeRicohProtocolProfile().id,
                rememberedChoice ? 1 : 0,
                saved ? 1 : 0);
  return selected;
}
#endif

void closeLiveView(const char* reason) {
  if (wifiPreview.isPreviewRunning()) {
    Serial.printf("LiveView: closing (%s)\n", reason != nullptr ? reason : "reset");
  }
  wifiPreview.stopPreview();
}

String preferredBleName() {
  if (cameraProfile.cameraName.length() > 0) {
    return cameraProfile.cameraName;
  }
  const std::string derivedName = deriveBleNameFromWifiSsid(cameraProfile.wifi.ssid.c_str());
  return String(derivedName.c_str());
}

String identifierForLog(const String& value, const char* redactedLabel) {
#ifdef RICOH_LOG_REDACT_IDENTIFIERS
  (void)value;
  return String(redactedLabel != nullptr ? redactedLabel : "<redacted>");
#else
  return value;
#endif
}

String bleAddressForAppLog(const String& address) {
#ifdef RICOH_LOG_REDACT_IDENTIFIERS
  if (address.length() >= 5) {
    return String("xx:xx:xx:xx:") + address.substring(address.length() - 5);
  }
  return String("<redacted-ble>");
#else
  return address;
#endif
}

bool timeReached(uint32_t deadlineMs) {
  return static_cast<int32_t>(millis() - deadlineMs) >= 0;
}

bool isCameraPowerOffDisconnectReason(int reason) {
  // On GR III, reason 0x213 was observed both during ordinary link loss and
  // normal power-off. The verified UUID Power=0 notification is the reliable
  // guard trigger, so a bare disconnect reason remains generic link loss.
  if (activeRicohProtocolProfile().generation == RicohCameraGeneration::Gr3) {
    return false;
  }
  return reason == RICOH_BLE_DISCONNECT_REMOTE_USER ||
         reason == RICOH_BLE_DISCONNECT_REMOTE_POWER_OFF;
}

bool cameraSleepGuardActive() {
  return cameraAutoWakeBlocked;
}

bool cameraSleepGuardCooldownActive() {
  return cameraAutoWakeBlocked &&
         cameraAutoWakeCooldownUntil != 0 &&
         !timeReached(cameraAutoWakeCooldownUntil);
}

bool cameraPowerProbeBackoffActive() {
  return cameraAutoWakeBlocked &&
         cameraPowerProbeBackoffUntil != 0 &&
         !timeReached(cameraPowerProbeBackoffUntil);
}

uint32_t cameraPowerProbeBackoffRemainingMs() {
  if (!cameraPowerProbeBackoffActive()) {
    return 0;
  }
  return cameraPowerProbeBackoffUntil - millis();
}

void scheduleCameraPowerProbeBackoff(const char* source) {
  cameraPowerProbeBackoffUntil = millis() + CAMERA_POWER_OFF_PROBE_BACKOFF_MS;
  Serial.printf("BLE guard: next power probe in %lums (%s)\n",
                static_cast<unsigned long>(CAMERA_POWER_OFF_PROBE_BACKOFF_MS),
                source != nullptr ? source : "camera standby");
}

void showCameraSleepGuardStatus(bool force = false) {
  String line2 = "Auto reconnect stopped";
  if (cameraSleepGuardCooldownActive()) {
    const uint32_t remainingSeconds =
        (cameraAutoWakeCooldownUntil - millis() + 999) / 1000;
    line2 = String("Ready in ") + remainingSeconds + "s";
  }
  showStatusIfChanged("Camera sleeping", line2, "Press A to wake", preferredBleName(), force);
}

void enterCameraSleepGuard(const char* source, int reason) {
  const char* guardSource = source != nullptr ? source : "camera standby";
  if (cameraAutoWakeBlocked) {
    if (reason != 0 && cameraAutoWakeDisconnectReason == 0) {
      cameraAutoWakeDisconnectReason = reason;
    }
    cameraPowerState = RicohCameraPowerState::OffOrShuttingDown;
    cameraOperationMode = RicohCameraOperationMode::Unknown;
    closeLiveView(guardSource);
    wifiPreview.disconnectWifi();
    bleCamera.disconnect();
    setCameraFlowState(CameraFlowState::CameraPowerOff, guardSource);
    showCameraSleepGuardStatus(false);
    lastFrameAt = millis();
    lastCameraRecoveryAt = millis();
    return;
  }

  cameraPowerState = RicohCameraPowerState::OffOrShuttingDown;
  cameraOperationMode = RicohCameraOperationMode::Unknown;
  cameraAutoWakeBlocked = true;
  cameraAutoWakeDisconnectReason = reason;
  cameraAutoWakeCooldownUntil = millis() + CAMERA_POWER_OFF_COOLDOWN_MS;
  cameraPowerProbeBackoffUntil = 0;

  closeLiveView(guardSource);
  wifiPreview.disconnectWifi();
  bleCamera.disconnect();
  setCameraFlowState(CameraFlowState::CameraPowerOff, guardSource);
  Serial.printf("BLE guard: remote disconnect reason=%d; auto wake paused, Button A required\n",
                reason);
  showCameraSleepGuardStatus(true);
  lastFrameAt = millis();
  lastCameraRecoveryAt = millis();
}

bool consumeCameraPowerOffNotification(const char* source) {
  if (!bleCamera.consumePowerOffNotification()) {
    return false;
  }

  enterCameraSleepGuard(source != nullptr ? source : "BLE power notify 0x00", RICOH_BLE_DISCONNECT_REMOTE_POWER_OFF);
  return true;
}

bool settleAndConsumeCameraPowerOffNotification(const char* source) {
  if (RICOH_BLE_POWER_NOTIFY_SETTLE_MS > 0) {
    delay(RICOH_BLE_POWER_NOTIFY_SETTLE_MS);
    yield();
  }
  return consumeCameraPowerOffNotification(source);
}

bool consumeCameraPowerOffDisconnect(const char* source) {
  const int reason = bleCamera.consumeDisconnectReason();
  if (!activeRicohProtocolProfile().capabilities.powerState) {
    if (reason != 0) {
      Serial.printf("BLE: profile=%s treats disconnect reason=%d as generic link loss (%s)\n",
                    activeRicohProtocolProfile().id,
                    reason,
                    source != nullptr ? source : "");
    }
    return false;
  }
  if (!isCameraPowerOffDisconnectReason(reason)) {
    return false;
  }

  enterCameraSleepGuard(source, reason);
  return true;
}

bool consumeCameraPowerOffDisconnectAfterReady(const char* source) {
  const int reason = bleCamera.consumeDisconnectReason();
  if (!activeRicohProtocolProfile().capabilities.powerState) {
    if (reason != 0) {
      Serial.printf("BLE: profile=%s ignores unverified power meaning for disconnect reason=%d (%s)\n",
                    activeRicohProtocolProfile().id,
                    reason,
                    source != nullptr ? source : "");
    }
    return false;
  }
  if (!isCameraPowerOffDisconnectReason(reason)) {
    return false;
  }

  if (appController.isPowerProtectedFlowState()) {
    enterCameraSleepGuard(source, reason);
    return true;
  }

  Serial.printf("BLE guard: ignoring pre-ready remote disconnect reason=%d source=%s\n",
                reason,
                source != nullptr ? source : "");
  return false;
}

void clearCameraSleepGuard(const char* source) {
  if (cameraAutoWakeBlocked) {
    Serial.printf("BLE guard: clearing guard (%s), previous disconnect reason=%d\n",
                  source != nullptr ? source : "manual",
                  cameraAutoWakeDisconnectReason);
  }
  cameraPowerState = RicohCameraPowerState::Unknown;
  cameraOperationMode = RicohCameraOperationMode::Unknown;
  cameraAutoWakeBlocked = false;
  cameraAutoWakeCooldownUntil = 0;
  cameraPowerProbeBackoffUntil = 0;
  cameraAutoWakeDisconnectReason = 0;
  bleCamera.clearDisconnectReason();
}

bool cameraSleepGuardBlocksFlow(const char* action) {
  (void)action;
  if (!cameraAutoWakeBlocked) {
    return false;
  }

  showCameraSleepGuardStatus(false);
  return true;
}

bool hasUsableCachedWifiCredentials() {
  return cameraProfile.wifi.cached && cameraProfile.wifi.ssid.length() > 0 && cameraProfile.bleAddress.length() > 0;
}

bool wifiCredentialsMatchProfile(const RicohBleWifiCredentials& credentials) {
  if (credentials.ssid != cameraProfile.wifi.ssid ||
      credentials.passphrase != cameraProfile.wifi.passphrase) {
    return false;
  }
  if (credentials.bssid.length() > 0 && credentials.bssid != cameraProfile.wifi.bssid) {
    return false;
  }
  if (credentials.channel != 0 && cameraProfile.wifi.channel != 0 && credentials.channel != cameraProfile.wifi.channel) {
    return false;
  }
  return true;
}

void saveWifiCredentialCache(const char* source) {
  if (cameraProfile.bleAddress.length() == 0 || cameraProfile.wifi.ssid.length() == 0) {
    return;
  }
  if (profileStore.saveWifiCredentials(cameraProfile.bleAddress, cameraProfile.wifi)) {
    cameraProfile.wifi.cached = true;
    Serial.printf("WiFi cache: saved (%s) ssid='%s' bssid='%s' channel=%u freq=%u\n",
                  source != nullptr ? source : "update",
                  identifierForLog(cameraProfile.wifi.ssid, "<redacted-ssid>").c_str(),
                  identifierForLog(cameraProfile.wifi.bssid, "<redacted-bssid>").c_str(),
                  static_cast<unsigned>(cameraProfile.wifi.channel),
                  static_cast<unsigned>(cameraProfile.wifi.frequencyMhz));
  }
}

void saveConnectedWifiBssidToCache(const char* source) {
  if (!grWifi.isConnected() || cameraProfile.bleAddress.length() == 0 || cameraProfile.wifi.ssid.length() == 0) {
    return;
  }

  const String connectedBssid = grWifi.bssidString();
  if (connectedBssid.length() > 0 && connectedBssid != String("00:00:00:00:00:00")) {
    if (cameraProfile.wifi.bssid != connectedBssid) {
      Serial.printf("WiFi cache: learned BSSID '%s' from connection (%s)\n",
                    identifierForLog(connectedBssid, "<redacted-bssid>").c_str(),
                    source != nullptr ? source : "connected");
    }
    cameraProfile.wifi.bssid = connectedBssid;
  }
  saveWifiCredentialCache(source != nullptr ? source : "connected");
}

void applyBleWifiCredentials(const RicohBleWifiCredentials& credentials, const char* source, bool persist) {
  const bool changed = credentials.ssid != cameraProfile.wifi.ssid ||
                       credentials.passphrase != cameraProfile.wifi.passphrase ||
                       credentials.bssid != cameraProfile.wifi.bssid ||
                       (credentials.frequencyMhz != 0 && credentials.frequencyMhz != cameraProfile.wifi.frequencyMhz) ||
                       (credentials.channel != 0 && credentials.channel != cameraProfile.wifi.channel);

  cameraProfile.wifi.ssid = credentials.ssid;
  cameraProfile.wifi.passphrase = credentials.passphrase;
  cameraProfile.wifi.bssid = credentials.bssid;
  cameraProfile.wifi.frequencyMhz = credentials.frequencyMhz;
  cameraProfile.wifi.channel = credentials.channel;

  Serial.printf("WiFi params: %s ssid='%s' channel=%u freq=%u changed=%d\n",
                source != nullptr ? source : "BLE",
                identifierForLog(cameraProfile.wifi.ssid, "<redacted-ssid>").c_str(),
                static_cast<unsigned>(cameraProfile.wifi.channel),
                static_cast<unsigned>(cameraProfile.wifi.frequencyMhz),
                changed ? 1 : 0);
  if (persist) {
    saveWifiCredentialCache(source);
  }
}

void scheduleWifiCacheRefresh() {
  if (!bleCamera.isConnected() || cameraProfile.bleAddress.length() == 0) {
    return;
  }
  wifiCacheRefreshPending = true;
  wifiCacheRefreshAfter = millis() + WIFI_CACHE_REFRESH_DELAY_MS;
}

void refreshWifiCacheIfDue() {
  if (!wifiCacheRefreshPending || !timeReached(wifiCacheRefreshAfter)) {
    return;
  }
  wifiCacheRefreshPending = false;
  if (!bleCamera.isConnected() || cameraSleepGuardActive()) {
    return;
  }

  RicohBleWifiCredentials fresh;
  const rvf::Result refreshCredentialsResult = bleCamera.waitForWifiCredentials(fresh, RICOH_BLE_WIFI_CREDENTIAL_WAIT_MS);
  if (refreshCredentialsResult.failed()) {
    Serial.printf("WiFi cache: deferred refresh failed: %s\n", bleCamera.lastError().c_str());
    return;
  }

  if (!wifiCredentialsMatchProfile(fresh)) {
    Serial.println("WiFi cache: BLE fresh params differ from cached/runtime params; updating cache for next boot");
  }
  applyBleWifiCredentials(fresh, "deferred BLE refresh", false);
  saveConnectedWifiBssidToCache("deferred BLE refresh");
}

void applyDefaultProfile() {
  if (!profileStore.load(cameraProfile)) {
    Serial.println("Profile: NVS open failed; using runtime defaults");
    cameraProfile = CameraProfile{};
  }

  if (cameraProfile.wifi.cameraIp.isEmpty()) {
    cameraProfile.wifi.cameraIp = GR_HOST;
  }
  wifiPreview.setEndpoint(cameraProfile.wifi.cameraIp.c_str(), GR_PORT);

  Serial.printf("Profile: camera='%s' ble='%s' ip='%s'\n",
                identifierForLog(cameraProfile.cameraName, "<ricoh-camera>").c_str(),
                bleAddressForAppLog(cameraProfile.bleAddress).c_str(),
                cameraProfile.wifi.cameraIp.c_str());
}

bool ensureCameraPowerReadyForWifi(const char* source) {
  if (!activeRicohProtocolProfile().capabilities.powerState) {
    cameraPowerState = RicohCameraPowerState::Unknown;
    cameraOperationMode = RicohCameraOperationMode::Unknown;
    Serial.printf("BLE: profile=%s skips unverified power and operation-mode reads\n",
                  activeRicohProtocolProfile().id);
    return true;
  }
  if (!cameraPowerPolicy.requiresPowerCheck()) {
    return true;
  }
  if (cameraSleepGuardBlocksFlow(source != nullptr ? source : "power guard")) {
    return false;
  }
  if (!bleCamera.isConnected()) {
    cameraPowerState = RicohCameraPowerState::Unknown;
    cameraOperationMode = RicohCameraOperationMode::Unknown;
    return false;
  }

  // A GR III only stays in BLE Startup for a short window after an explicit
  // Button A wake request. Send the WLAN request first; read-only power checks
  // and shutter discovery can otherwise consume the entire wake window.
  if (cameraManualWakeOverride &&
      activeRicohProtocolProfile().generation == RicohCameraGeneration::Gr3) {
    cameraPowerState = RicohCameraPowerState::Unknown;
    cameraOperationMode = RicohCameraOperationMode::Unknown;
    Serial.println("BLE: GR III manual wake fast path; opening WiFi before power reads");
    return true;
  }

  setCameraFlowState(CameraFlowState::CheckingCameraPower, source != nullptr ? source : "check camera power");
  showStatusIfChanged("BLE_READY", "Checking power", cameraProfile.cameraName, "", true);
  RicohCameraPowerState nextState = RicohCameraPowerState::Unknown;
  bool readOk = false;
  const uint8_t retries = RICOH_BLE_POWER_READ_RETRIES == 0 ? 1 : RICOH_BLE_POWER_READ_RETRIES;
  for (uint8_t attempt = 0; attempt < retries; ++attempt) {
    const rvf::Result powerReadResult = bleCamera.readPowerState(nextState);
    if (powerReadResult.ok()) {
      readOk = true;
      break;
    }
    Serial.printf("BLE: power read attempt %u/%u failed: %s\n",
                  static_cast<unsigned>(attempt + 1),
                  static_cast<unsigned>(retries),
                  bleCamera.lastError().c_str());
    delay(120);
    yield();
  }

  cameraPowerState = readOk ? nextState : RicohCameraPowerState::Unknown;
  if (consumeCameraPowerOffNotification("BLE power notify during power check")) {
    return false;
  }

  cameraOperationMode = RicohCameraOperationMode::Unknown;
  bool operationModeReadOk = false;
  if (cameraPowerPolicy.shouldReadOperationMode(readOk, toPolicyPowerStatus(cameraPowerState))) {
    const uint8_t modeRetries = RICOH_BLE_OPERATION_MODE_READ_RETRIES == 0 ? 1 : RICOH_BLE_OPERATION_MODE_READ_RETRIES;
    for (uint8_t attempt = 0; attempt < modeRetries; ++attempt) {
      const rvf::Result operationModeResult = bleCamera.readOperationMode(cameraOperationMode);
      if (operationModeResult.ok()) {
        operationModeReadOk = true;
        break;
      }
      Serial.printf("BLE: operation mode read attempt %u/%u failed: %s\n",
                    static_cast<unsigned>(attempt + 1),
                    static_cast<unsigned>(modeRetries),
                    bleCamera.lastError().c_str());
      delay(80);
      yield();
    }

    if (cameraPowerPolicy.blocksStandbyOperationMode(operationModeReadOk,
                                                     toPolicyOperationStatus(cameraOperationMode),
                                                     cameraManualWakeOverride)) {
      Serial.printf("WiFi blocked: camera operation mode=%s while power=%s source=%s\n",
                    cameraOperationModeName(cameraOperationMode),
                    cameraPowerStateName(cameraPowerState),
                    source != nullptr ? source : "");
      showStatusIfChanged("Camera standby",
                          cameraOperationModeName(cameraOperationMode),
                          "Auto WiFi blocked",
                          "Button A: wake",
                          true);
      enterCameraSleepGuard("BLE operation mode standby", RICOH_BLE_DISCONNECT_REMOTE_POWER_OFF);
      return false;
    }
  }

  if (consumeCameraPowerOffNotification("BLE power notify before WiFi allow")) {
    return false;
  }

  if (cameraPowerPolicy.mayActivateWifi(readOk,
                                        toPolicyPowerStatus(cameraPowerState),
                                        cameraManualWakeOverride)) {
    if (cameraManualWakeOverride && operationModeReadOk &&
        isCameraStandbyOperationMode(cameraOperationMode)) {
      Serial.printf("BLE: operation mode %s; manual wake override allows WiFi\n",
                    cameraOperationModeName(cameraOperationMode));
    }
    if (cameraAutoWakeBlocked) {
      clearCameraSleepGuard("camera power on");
    }
    const rvf::Result powerNotifyResult = bleCamera.enablePowerStateNotify();
    if (powerNotifyResult.failed()) {
      Serial.printf("BLE: power notify subscribe failed: %s\n", bleCamera.lastError().c_str());
    }
    if (settleAndConsumeCameraPowerOffNotification("BLE power notify before WiFi allow")) {
      return false;
    }
    return true;
  }

  if (cameraPowerPolicy.allowsWifiWhenPowerUnknown(readOk)) {
    Serial.println("BLE: power state unknown; config allows WiFi open");
    return true;
  }

  const char* reason = cameraPowerPolicy.blockedReason(readOk, toPolicyPowerStatus(cameraPowerState));
  Serial.printf("WiFi blocked: camera power state=%s readOk=%d source=%s\n",
                cameraPowerStateName(cameraPowerState),
                readOk ? 1 : 0,
                source != nullptr ? source : "");
  showStatusIfChanged("Camera standby",
                      readOk ? "Power OFF" : "Power unknown",
                      "Auto WiFi blocked",
                      "Button A: wake",
                      true);
  enterCameraSleepGuard(reason, RICOH_BLE_DISCONNECT_REMOTE_POWER_OFF);
  return false;
}

bool activateCameraWifiOverBle() {
  if (!RICOH_BLE_AUTO_WLAN_ON_BOOT) {
    return true;
  }
  if (cameraSleepGuardBlocksFlow("WiFi open")) {
    return false;
  }
  if (!bleCamera.isConnected()) {
    showStatusIfChanged("BLE not ready", "Cannot open WiFi", "", "", true);
    return false;
  }
  if (!ensureCameraPowerReadyForWifi("WiFi open")) {
    return false;
  }
  if (settleAndConsumeCameraPowerOffNotification("BLE power notify before WiFi open")) {
    return false;
  }

  showStatusIfChanged("BLE_READY", "Opening WiFi", cameraProfile.cameraName, "", true);
  setCameraFlowState(CameraFlowState::ActivatingWifi, "BLE WiFi ON");
  const rvf::Result openWifiResult = bleCamera.openWifi();
  if (openWifiResult.failed()) {
    Serial.printf("BLE: Wi-Fi open failed: %s\n", bleCamera.lastError().c_str());
    showStatusIfChanged("BLE WiFi failed", bleCamera.lastError(), "", "", true);
    setCameraFlowState(CameraFlowState::BleReady, "BLE WiFi open failed");
    return false;
  }

  if (cameraManualWakeOverride &&
      activeRicohProtocolProfile().generation == RicohCameraGeneration::Gr3 &&
      activeRicohProtocolProfile().capabilities.powerStateNotify) {
    const rvf::Result powerNotifyResult = bleCamera.enablePowerStateNotify();
    if (powerNotifyResult.failed()) {
      Serial.printf("BLE: post-wake power notify subscribe failed: %s\n",
                    bleCamera.lastError().c_str());
    }
  }

  if (cameraManualWakeOverride &&
      activeRicohProtocolProfile().generation == RicohCameraGeneration::Gr3) {
    const rvf::Result captureModeResult = bleCamera.enterCaptureMode();
    if (captureModeResult.failed()) {
      Serial.printf("BLE: GR III post-wake Capture request failed: %s\n",
                    bleCamera.lastError().c_str());
    } else {
      RicohCameraOperationMode confirmedMode = RicohCameraOperationMode::Unknown;
      const rvf::Result confirmResult = bleCamera.readOperationMode(confirmedMode);
      cameraOperationMode = confirmResult.ok()
                              ? confirmedMode
                              : RicohCameraOperationMode::Unknown;
      Serial.printf("BLE: GR III post-wake Capture confirmation=%s read_ok=%u\n",
                    cameraOperationModeName(cameraOperationMode),
                    confirmResult.ok() ? 1U : 0U);
    }
  }

  showStatusIfChanged("BLE WiFi sent", "Waiting WiFi params", cameraProfile.cameraName, "", true);
  if (RICOH_BLE_POST_WLAN_ON_WAIT_MS > 0) {
    delay(RICOH_BLE_POST_WLAN_ON_WAIT_MS);
  }
  return true;
}

bool hasStoredBleIdentity() {
  return cameraProfile.bleAddress.length() > 0;
}

String displayBleName(const RicohBleDeviceInfo& info) {
  String connectedName = info.name.length() > 0 ? info.name : preferredBleName();
  if (connectedName.isEmpty()) {
    connectedName = "RICOH GR";
  }
  return connectedName;
}

bool hasAdvertisedCameraIdentity(const RicohBleDeviceInfo& info) {
  return info.name.length() > 0 ||
         info.hasInfoService ||
         info.hasCameraService ||
         info.hasShootingService ||
         info.hasControlService;
}

bool shouldSkipWeakStoredIdentityCandidate(const RicohBleDeviceInfo& info, bool firstBootPairing) {
  return !firstBootPairing &&
         hasStoredBleIdentity() &&
         info.address.equalsIgnoreCase(cameraProfile.bleAddress) &&
         !hasAdvertisedCameraIdentity(info);
}

bool shouldDelayStoredIdentityPowerProbe(const RicohBleDeviceInfo& info, bool firstBootPairing) {
  return !firstBootPairing &&
         hasStoredBleIdentity() &&
         info.address.equalsIgnoreCase(cameraProfile.bleAddress) &&
         cameraPowerProbeBackoffActive();
}

bool shouldBackoffAfterStoredIdentityConnectFailure(const RicohBleDeviceInfo& info,
                                                    const String& errorText,
                                                    bool firstBootPairing) {
  if (!activeRicohProtocolProfile().capabilities.powerState) {
    return false;
  }
  if (firstBootPairing || !hasStoredBleIdentity()) {
    return false;
  }
  if (!bleCandidateMatchesStoredIdentity(cameraProfile.bleAddress.c_str(), info.address.c_str())) {
    return false;
  }
  return shouldTreatBleSecurityFailureAsStandby(cameraManualWakeOverride,
                                                 errorText.c_str());
}

void deferStoredIdentityPowerProbeAfterConnectFailure(const String& errorText) {
  cameraPowerState = RicohCameraPowerState::Unknown;
  cameraOperationMode = RicohCameraOperationMode::Unknown;
  cameraAutoWakeBlocked = true;
  if (cameraAutoWakeDisconnectReason == 0) {
    cameraAutoWakeDisconnectReason = RICOH_BLE_DISCONNECT_REMOTE_POWER_OFF;
  }
  cameraAutoWakeCooldownUntil = millis() + CAMERA_POWER_OFF_COOLDOWN_MS;
  cameraPowerProbeBackoffUntil = 0;
  Serial.printf("BLE guard: connect failed while camera is likely in standby; Button A required (%s)\n",
                errorText.c_str());
}

void saveConnectedBleIdentity(const String& connectedName, const RicohBleDeviceInfo& info) {
  cameraProfile.cameraName = connectedName;
  cameraProfile.bleAddress = info.address;
  cameraProfile.bleAddressType = info.addressType;
  cameraProfile.bleAddressTypeKnown = true;
  cameraProfile.bleBonded = bleCamera.isBonded(info);
  profileStore.saveBleIdentity(cameraProfile.cameraName,
                               cameraProfile.bleAddress,
                               cameraProfile.bleAddressType,
                               cameraProfile.bleBonded);
}

#ifdef RICOH_ENABLE_INTERACTIVE_PAIRING
void clearPairingCodeInput() {
  for (size_t i = 0; i < pairingDigits.length(); ++i) {
    pairingDigits.setCharAt(i, '\0');
  }
  pairingDigits = String();
  pairingCodeInput.clear();
}

bool submitPairingCode(uint32_t passkey, const char* source) {
  const bool accepted = ricohBle.submitPairingPasskey(passkey);
  Serial.printf("PAIRING_CODE_SUBMITTED,source=%s,status=%s,error=%s\n",
                source != nullptr ? source : "unknown",
                accepted ? "ok" : "failed",
                accepted ? "none" : ricohBle.lastError().c_str());
  clearPairingCodeInput();
  showStatusIfChanged("GR III pairing",
                      accepted ? "Code submitted" : "Code rejected",
                      accepted ? "Authenticating..." : ricohBle.lastError(),
                      "",
                      true);
  // If the camera rejects the code, the next BLE service pass reopens a
  // freshly cleared input screen. An accepted code clears the request itself.
  pairingPromptShown = false;
  return accepted;
}
#endif

bool serviceButtonsDuringBleOperation() {
#ifdef RICOH_ENABLE_INTERACTIVE_PAIRING
  if (!ricohBle.pairingPasskeyRequested()) {
    if (pairingPromptShown || pairingDigits.length() > 0) {
      clearPairingCodeInput();
    }
    pairingPromptShown = false;
  } else {
    if (!pairingPromptShown) {
      clearPairingCodeInput();
      ui.showPairingCode(pairingCodeInput.digits(), pairingCodeInput.cursor());
      Serial.println("PAIRING_CODE_UI_READY,controls=A_increment,B_next,A_hold_submit,usb_fallback=1");
      pairingPromptShown = true;
    }

    while (Serial.available()) {
      const char c = static_cast<char>(Serial.read());
      if (c == '\r' || c == '\n') {
        if (pairingDigits.length() == 6) {
          const uint32_t passkey = static_cast<uint32_t>(pairingDigits.toInt());
          submitPairingCode(passkey, "usb");
        } else if (pairingDigits.length() > 0) {
          clearPairingCodeInput();
          Serial.println("PAIRING_CODE_INVALID,expected=6_decimal_digits");
          ui.showPairingCode(pairingCodeInput.digits(), pairingCodeInput.cursor());
        }
        continue;
      }
      if (c >= '0' && c <= '9' && pairingDigits.length() < 6) {
        pairingDigits += c;
      } else if (c == 0x08 || c == 0x7F) {
        if (pairingDigits.length() > 0) {
          pairingDigits.remove(pairingDigits.length() - 1);
        }
      } else if (c >= 0x20) {
        clearPairingCodeInput();
        Serial.println("PAIRING_CODE_INVALID,expected=6_decimal_digits");
        ui.showPairingCode(pairingCodeInput.digits(), pairingCodeInput.cursor());
      }
    }

    const ButtonEvents events = buttons.poll();
    if (events.resetPairing) {
      clearPairingCodeInput();
      key2PairingResetRequested = true;
      Serial.println("BLE pairing reset: requested during pairing code input");
      return true;
    }
    if (events.buttonAHold) {
      submitPairingCode(pairingCodeInput.value(), "sticks3");
      return false;
    }

    bool redraw = false;
    if (events.buttonAClick) {
      pairingCodeInput.incrementSelected();
      redraw = true;
    }
    if (events.buttonB) {
      pairingCodeInput.selectNext();
      redraw = true;
    }
    if (redraw) {
      ui.showPairingCode(pairingCodeInput.digits(), pairingCodeInput.cursor());
    }
    return false;
  }
#endif

  const ButtonEvents events = buttons.poll();
  if (!events.resetPairing) {
    return false;
  }

  key2PairingResetRequested = true;
  Serial.println("BLE pairing reset: requested during BLE operation");
  return true;
}

bool resetBlePairingIfRequested() {
  if (!key2PairingResetRequested) {
    return false;
  }
  key2PairingResetRequested = false;
  resetBlePairingFromKey2();
  return true;
}

bool runBleDiscoveryAtBoot() {
  if (cameraSleepGuardBlocksFlow("BLE discovery")) {
    return false;
  }
  const bool firstBootPairing = !hasStoredBleIdentity();
  const uint8_t configuredAttempts = firstBootPairing
                                       ? FIRST_BOOT_BLE_PAIRING_ATTEMPTS
                                       : (setupCameraFlowActive ? 1 : BLE_CONNECT_ATTEMPTS);
  const uint8_t attempts = configuredAttempts == 0 ? 1 : configuredAttempts;
  uint8_t consecutiveConnectFailures = 0;
  String retryPreferredAddress = cameraProfile.bleAddress;
  String retryPreferredName = preferredBleName();
  bool bondedFastSecurityAttempted = false;

  if (firstBootPairing) {
    Serial.printf("BLE: no stored identity; pairing scan up to %u rounds\n", static_cast<unsigned>(attempts));
  } else if (setupCameraFlowActive) {
    Serial.printf("BLE: stored identity; setup quick scan preferred address='%s' name='%s'\n",
                  bleAddressForAppLog(cameraProfile.bleAddress).c_str(),
                  identifierForLog(preferredBleName(), "<ricoh-camera>").c_str());
  } else {
    Serial.printf("BLE: stored identity; scanning preferred address='%s' name='%s'\n",
                  bleAddressForAppLog(cameraProfile.bleAddress).c_str(),
                  identifierForLog(preferredBleName(), "<ricoh-camera>").c_str());
  }

  for (uint8_t attempt = 1; attempt <= attempts; ++attempt) {
    if (resetBlePairingIfRequested()) {
      return false;
    }
    bool skipRetryDelay = false;
    const String bleName = retryPreferredName;
    setCameraFlowState(CameraFlowState::ScanningCamera, "BLE discovery");
    showStatusIfChanged(firstBootPairing ? "Pairing GR BLE" : "Scanning GR BLE",
                        cameraProfile.bleAddress,
                        bleName,
                        String("Attempt ") + attempt + "/" + attempts,
                        true);

    RicohBleDeviceInfo info = bleCamera.scanCamera(retryPreferredAddress, bleName, BLE_SCAN_SECONDS);
    if (resetBlePairingIfRequested()) {
      return false;
    }
    if (!info.found) {
      showStatusIfChanged("BLE not found", "Retrying...", "", "", true);
    } else if (!info.connectable) {
      Serial.printf("BLE: scan selected non-connectable candidate name='%s' addr=%s; retrying\n",
                    identifierForLog(info.name, "<ricoh-camera>").c_str(),
                    bleAddressForAppLog(info.address).c_str());
      showStatusIfChanged("BLE not connectable", info.address, "Retrying...", "", true);
    } else if (!bleCandidateMatchesStoredIdentity(cameraProfile.bleAddress.c_str(), info.address.c_str())) {
      Serial.printf("BLE: ignoring non-stored camera addr=%s name='%s'; waiting for stored addr=%s\n",
                    bleAddressForAppLog(info.address).c_str(),
                    identifierForLog(info.name, "<ricoh-camera>").c_str(),
                    bleAddressForAppLog(cameraProfile.bleAddress).c_str());
      showStatusIfChanged("Waiting stored camera",
                          cameraProfile.cameraName,
                          cameraProfile.bleAddress,
                          "Other GR ignored",
                          true);
    } else if (shouldDelayStoredIdentityPowerProbe(info, firstBootPairing)) {
      Serial.printf("BLE: skipping standby power probe for %lums addr=%s name='%s'\n",
                    static_cast<unsigned long>(cameraPowerProbeBackoffRemainingMs()),
                    bleAddressForAppLog(info.address).c_str(),
                    identifierForLog(info.name, "<ricoh-camera>").c_str());
      showStatusIfChanged("Camera standby", "Waiting power on", "Auto scan active", preferredBleName(), true);
      // Waiting for the target camera's power-probe cooldown is not a failed
      // connection. Preserve the retry budget so a rebooting camera still gets
      // all configured connection attempts after the cooldown expires.
      --attempt;
    } else if (shouldSkipWeakStoredIdentityCandidate(info, firstBootPairing)) {
      Serial.printf("BLE: weak stored-address candidate addr=%s rssi=%d has_name=%d services=%d%d%d%d; waiting for camera power on\n",
                    bleAddressForAppLog(info.address).c_str(),
                    info.rssi,
                    info.name.length() > 0 ? 1 : 0,
                    info.hasInfoService ? 1 : 0,
                    info.hasCameraService ? 1 : 0,
                    info.hasShootingService ? 1 : 0,
                    info.hasControlService ? 1 : 0);
      showStatusIfChanged("Camera standby", "Waiting power on", "Auto scan active", preferredBleName(), true);
    } else {
      const String connectedName = displayBleName(info);

      // The first scan may intentionally spend the full discovery window
      // choosing a camera. Once selected, remember it for this boot attempt so
      // retries stop as soon as that address advertises again.
      retryPreferredAddress = info.address;
      if (info.name.length() > 0) {
        retryPreferredName = info.name;
      }

      showStatusIfChanged("BLE camera found", connectedName, info.address, "Connecting...", true);
      setCameraFlowState(CameraFlowState::ConnectingBle, "BLE scan candidate");
      RicohBleConnectOptions options;
      options.timeoutMs = BLE_CONNECT_TIMEOUT_MS;
      const bool bonded = bleCamera.isBonded(info);
      const bool useBondedFastSecurity = bonded && !bondedFastSecurityAttempted;
      if (useBondedFastSecurity) {
        bondedFastSecurityAttempted = true;
      }
      options.securityWaitMs = useBondedFastSecurity
                                 ? activeRicohProtocolProfile().bondedSecurityWaitMs
                                 : activeRicohProtocolProfile().firstPairingSecurityWaitMs;
      options.preConnectDelayMs = BLE_SCAN_TO_CONNECT_DELAY_MS;
      options.exchangeMtu = false;
      options.requireAuthentication = activeRicohProtocolProfile().requireAuthentication;
      options.requireBond = activeRicohProtocolProfile().requireBond;
      options.prepareShutter = !(cameraManualWakeOverride &&
                                 activeRicohProtocolProfile().generation == RicohCameraGeneration::Gr3);

      Serial.printf("BLE: connect policy profile=%s bonded=%d fast_security=%d security_wait=%lums auth=%d bond=%d\n",
                    activeRicohProtocolProfile().id,
                    bonded ? 1 : 0,
                    useBondedFastSecurity ? 1 : 0,
                    static_cast<unsigned long>(options.securityWaitMs),
                    options.requireAuthentication ? 1 : 0,
                    options.requireBond ? 1 : 0);

      const rvf::Result connectResult = bleCamera.connectCamera(info, options);
      if (resetBlePairingIfRequested()) {
        return false;
      }
      if (connectResult.ok()) {
        saveConnectedBleIdentity(connectedName, info);
        showStatusIfChanged("BLE link ready", cameraProfile.cameraName, info.address, "WiFi via BLE", true);
        setCameraFlowState(CameraFlowState::BleReady, "BLE connected");
        return true;
      }

      Serial.printf("BLE: connect attempt %u/%u failed: %s\n",
                    static_cast<unsigned>(attempt),
                    static_cast<unsigned>(attempts),
                    bleCamera.lastError().c_str());
      if (shouldBackoffAfterStoredIdentityConnectFailure(info, bleCamera.lastError(), firstBootPairing)) {
        deferStoredIdentityPowerProbeAfterConnectFailure(bleCamera.lastError());
      }
      consumeCameraPowerOffDisconnectAfterReady("BLE connect failed");
      showStatusIfChanged("BLE connect failed", bleCamera.lastError(), "Retrying...", "", true);
      bleCamera.disconnect();
      if (bleCamera.lastFailureWasResourceExhausted()) {
        Serial.println("BLE: host resources exhausted during connect; rebuild stack objects before retry");
        bleCamera.resetStack(true);
        consecutiveConnectFailures = 0;
        skipRetryDelay = true;
      } else {
        consecutiveConnectFailures++;
        if (BLE_STACK_RESET_AFTER_FAILURES > 0 && consecutiveConnectFailures >= BLE_STACK_RESET_AFTER_FAILURES) {
          bleCamera.resetStack();
          consecutiveConnectFailures = 0;
          skipRetryDelay = true;
        }
      }
    }

    if (attempt < attempts && !skipRetryDelay) {
      delay(BLE_CONNECT_RETRY_DELAY_MS);
      yield();
      if (resetBlePairingIfRequested()) {
        return false;
      }
    }
  }

  showStatusIfChanged("BLE unavailable", "Return BLE scan", preferredBleName(), "", true);
  setCameraFlowState(CameraFlowState::BleScan, "BLE attempts exhausted");
  bleCamera.resetStack();
  return false;
}

bool bleStillConnectedForWifi() {
  return bleCamera.isConnected();
}

bool wifiStillConnectedForController() {
  return grWifi.isConnected();
}

bool connectWifiFromProfile(bool forceStatus, bool requireBleAnchor = false, uint32_t totalTimeoutMs = WIFI_CONNECT_TIMEOUT_MS, bool allowFullScanFallback = true) {
  wifiPreview.setEndpoint(cameraProfile.wifi.cameraIp.c_str(), GR_PORT);
  showStatusIfChanged("Connecting WiFi", cameraProfile.wifi.ssid, cameraProfile.wifi.cameraIp, "", forceStatus);
  Serial.printf("WiFi: connecting ssid='%s' bssid='%s' channel=%u freq=%u\n",
                identifierForLog(cameraProfile.wifi.ssid, "<redacted-ssid>").c_str(),
                identifierForLog(cameraProfile.wifi.bssid, "<redacted-bssid>").c_str(),
                static_cast<unsigned>(cameraProfile.wifi.channel),
                static_cast<unsigned>(cameraProfile.wifi.frequencyMhz));

  bool connected = false;
  const uint8_t channel = cameraProfile.wifi.channel;
  const uint32_t hintTimeout = WIFI_CHANNEL_HINT_CONNECT_TIMEOUT_MS < totalTimeoutMs
                                 ? WIFI_CHANNEL_HINT_CONNECT_TIMEOUT_MS
                                 : totalTimeoutMs;

  if (channel != 0) {
    connected = wifiPreview.connectWifi(cameraProfile.wifi.ssid.c_str(),
                                        cameraProfile.wifi.passphrase.c_str(),
                                        cameraProfile.wifi.bssid.c_str(),
                                        channel,
                                        hintTimeout,
                                        requireBleAnchor ? bleStillConnectedForWifi : nullptr)
                  .ok();

    if (allowFullScanFallback && !connected && (!requireBleAnchor || bleStillConnectedForWifi())) {
      uint32_t fallbackTimeout = totalTimeoutMs > hintTimeout ? totalTimeoutMs - hintTimeout : totalTimeoutMs;
      if (fallbackTimeout < 1000) {
        fallbackTimeout = totalTimeoutMs;
      }
      Serial.printf("WiFi: channel hint %u failed; fallback to full scan timeout=%lums\n",
                    static_cast<unsigned>(channel),
                    static_cast<unsigned long>(fallbackTimeout));
      connected = wifiPreview.connectWifi(cameraProfile.wifi.ssid.c_str(),
                                          cameraProfile.wifi.passphrase.c_str(),
                                          cameraProfile.wifi.bssid.c_str(),
                                          0,
                                          fallbackTimeout,
                                          requireBleAnchor ? bleStillConnectedForWifi : nullptr)
                    .ok();
    }
  } else {
    connected = wifiPreview.connectWifi(cameraProfile.wifi.ssid.c_str(),
                                        cameraProfile.wifi.passphrase.c_str(),
                                        cameraProfile.wifi.bssid.c_str(),
                                        0,
                                        totalTimeoutMs,
                                        requireBleAnchor ? bleStillConnectedForWifi : nullptr)
                  .ok();
  }

  if (connected) {
    showStatusIfChanged("WiFi connected", grWifi.localIPString(), cameraProfile.wifi.cameraIp, "", true);
    Serial.printf("WiFi: connected ip=%s rssi=%ld\n", grWifi.localIPString().c_str(), static_cast<long>(grWifi.rssi()));
    return true;
  }

  showStatusIfChanged("WiFi pending", grWifi.statusText(), cameraProfile.wifi.ssid, "", true);
  Serial.printf("WiFi: connect failed status=%s\n", grWifi.statusText().c_str());
  return false;
}

bool fetchCameraPropsForController() {
  const rvf::Result propsResult = wifiPreview.fetchProps(pendingCameraProps, PROPS_TIMEOUT_MS);
  if (propsResult.failed()) {
    return false;
  }
  return true;
}

void onHttpProbeFailedForController() {
  Serial.printf("HTTP: props probe failed: %s\n", wifiPreview.lastError().c_str());
  showStatusIfChanged("HTTP probe failed", wifiPreview.lastError(), "Back to BLE scan", "", true);
}

void onHttpProbeSucceededForController() {
  cameraProps = pendingCameraProps;
  lastPropsAt = millis();
  Serial.printf("HTTP: camera ready model='%s' battery='%s'\n", cameraProps.model.c_str(), cameraProps.battery.c_str());
  showStatusIfChanged("HTTP Probe OK", cameraProps.model, cameraProps.battery, "LiveView next", true);

  // Manual GR III wake deliberately postpones GATT shutter discovery so the
  // Wi-Fi activation write wins the short BLE Startup race. Once HTTP responds,
  // the camera is stable and the cache can be prepared without delaying A.
  if (bleCamera.shutterReady()) {
    const rvf::Result shutterPrepareResult = bleCamera.prepareShutter();
    if (shutterPrepareResult.failed()) {
      Serial.printf("BLE: post-HTTP shutter prepare deferred: %s\n",
                    bleCamera.lastError().c_str());
    }
  }
}

void showStartingLiveViewForController() {
  showStatusIfChanged("Starting LiveView", grWifi.localIPString(), cameraProps.model, cameraProps.battery, true);
}

bool openLiveViewForController() {
  const rvf::Result previewResult = wifiPreview.startPreview();
  if (previewResult.failed()) {
    return false;
  }
  return true;
}

void onLiveViewOpenFailedForController() {
  Serial.printf("LiveView: open failed: %s\n", wifiPreview.lastError().c_str());
  showStatusIfChanged("LiveView failed", wifiPreview.lastError(), "Back to BLE scan", "", true);
}

void onLiveViewOpenedForController() {
  lastFrameAt = millis();
  lastLiveViewActivityAt = lastFrameAt;
  previewFrameBuffer.resetRuntimeStats();
  Serial.println("LiveView: connected");
}

bool cameraRecoveryInProgressForController() {
  return cameraRecoveryInProgress;
}

uint32_t lastCameraRecoveryAtForController() {
  return lastCameraRecoveryAt;
}

void setLastCameraRecoveryAtForController(uint32_t timestampMs) {
  lastCameraRecoveryAt = timestampMs;
}

void setCameraRecoveryInProgressForController(bool inProgress) {
  cameraRecoveryInProgress = inProgress;
}

void showRecoveryBleReadyRetryForController(const char* reason) {
  showStatusIfChanged("Camera recovery", reason != nullptr ? reason : "reconnect", "BLE_READY retry", "", true);
}

void showRecoveryBleScanForController(const char* reason) {
  showStatusIfChanged("Camera recovery", reason != nullptr ? reason : "reconnect", "Back to BLE scan", "", true);
}

void shortRecoveryDelayForController() {
  delay(100);
}

void onRecoveryGuardBlockedForController() {
  lastFrameAt = millis();
  lastCameraRecoveryAt = millis();
  cameraRecoveryInProgress = false;
}

void onRecoveryFinishedForController(bool recovered) {
  lastFrameAt = millis();
  lastCameraRecoveryAt = recovered ? millis() : 0;
  cameraRecoveryInProgress = false;
}

void requestManualCameraWakeForController(const char* source) {
  requestManualCameraWake(source);
}

bool shutterReadyForController() {
  return bleCamera.shutterReady();
}

void showShutterBleNotReadyForController() {
  showStatusIfChanged("Button A shutter", "BLE not ready", "Back to BLE scan", "", true);
}

bool shootForController() {
  const uint32_t dispatchAt = millis();
  const uint32_t buttonToDispatchMs =
      lastShutterButtonDetectedAt == 0 ? 0 : dispatchAt - lastShutterButtonDetectedAt;
  // Keep the current LiveView frame visible and dispatch BLE immediately.
  // A full-screen status draw here made the first shot look like a reconnect
  // while GR III was still discovering its shutter characteristic.
  const uint32_t uiElapsedMs = 0;
  const uint32_t bleStartedAt = millis();
  // Button B owns autofocus. Button A releases the shutter at the current
  // focus position and must not start another AF cycle.
  const rvf::Result shootResult = bleCamera.shoot(false);
  const uint32_t bleElapsedMs = millis() - bleStartedAt;
  const uint32_t totalMs =
      lastShutterButtonDetectedAt == 0 ? 0 : millis() - lastShutterButtonDetectedAt;
  Serial.printf("SHUTTER_TIMING,profile=%s,poll_gap_upper_ms=%lu,button_to_dispatch_ms=%lu,ui_ms=%lu,ble_call_ms=%lu,total_to_ble_done_ms=%lu,status=%s\n",
                activeRicohProtocolProfile().id,
                static_cast<unsigned long>(lastShutterButtonPollGapMs),
                static_cast<unsigned long>(buttonToDispatchMs),
                static_cast<unsigned long>(uiElapsedMs),
                static_cast<unsigned long>(bleElapsedMs),
                static_cast<unsigned long>(totalMs),
                shootResult.ok() ? "ok" : "failed");
  return shootResult.ok();
}

void onShutterOkForController() {
  Serial.println("Button A: BLE shutter accepted; LiveView kept");
}

void onShutterFailedForController() {
  Serial.printf("Button A: BLE shutter failed: %s\n", bleCamera.lastError().c_str());
  showStatusIfChanged("Button A BLE failed", bleCamera.lastError(), "Preview kept", "", true);
}

bool previewKeptAfterShutterFailureForController() {
  return appController.isPreviewActive() && grWifi.isConnected() && wifiPreview.isPreviewRunning();
}

bool focusReadyForController() {
  return appController.isPreviewActive() &&
         grWifi.isConnected() &&
         wifiPreview.isPreviewRunning();
}

void showFocusUnavailableForController() {
  showStatusIfChanged("Button B focus", "LiveView not ready", "Start preview first", "", true);
}

bool focusForController() {
  // The focus request can briefly pause the MJPEG stream. Refresh both
  // watchdog timestamps around the blocking HTTP call so normal AF time is not
  // mistaken for a dead LiveView connection.
  lastFrameAt = millis();
  lastLiveViewActivityAt = lastFrameAt;
  const uint32_t startedAt = millis();
  const rvf::Result focusResult = wifiPreview.focus(FOCUS_TIMEOUT_MS);
  lastFocusActionError = focusResult.failed() ? focusResult.message : String();
  rvf::Result previewResumeResult = rvf::Result::failure(rvf::ErrorCode::PreviewTimeout,
                                                         "LiveView reopen not attempted");
  for (uint8_t attempt = 0; attempt < FOCUS_PREVIEW_REOPEN_ATTEMPTS; ++attempt) {
    previewResumeResult = wifiPreview.startPreview(FOCUS_PREVIEW_REOPEN_TIMEOUT_MS);
    if (previewResumeResult.ok()) {
      break;
    }
    Serial.printf("FOCUS_PREVIEW_REOPEN,attempt=%u,status=failed,error=%s\n",
                  static_cast<unsigned>(attempt + 1),
                  wifiPreview.lastError().c_str());
    if (attempt + 1 < FOCUS_PREVIEW_REOPEN_ATTEMPTS) {
      delay(FOCUS_PREVIEW_REOPEN_RETRY_MS);
      yield();
    }
  }
  const uint32_t finishedAt = millis();
  if (previewResumeResult.failed()) {
    lastFocusActionError = previewResumeResult.message;
  }
  lastFrameAt = finishedAt;
  lastLiveViewActivityAt = finishedAt;
  Serial.printf("FOCUS_TIMING,profile=%s,total_ms=%lu,focus_status=%s,preview_reopen=%s\n",
                activeRicohProtocolProfile().id,
                static_cast<unsigned long>(finishedAt - startedAt),
                focusResult.ok() ? "ok" : "failed",
                previewResumeResult.ok() ? "ok" : "failed");
  return focusResult.ok() && previewResumeResult.ok();
}

void onFocusOkForController() {
  Serial.println("Button B: focus-only request accepted; shutter not triggered");
}

void onFocusFailedForController() {
  const String error = lastFocusActionError.length()
                         ? lastFocusActionError
                         : String("Focus or LiveView resume failed");
  Serial.printf("Button B: focus failed: %s\n", error.c_str());
  showStatusIfChanged("Button B focus",
                      "AF request failed",
                      error,
                      "Preview recovery",
                      true);
}

void showCameraSleepGuardStatusForController() {
  showCameraSleepGuardStatus(false);
}

bool previewStreamRunningForController() {
  return wifiPreview.isPreviewRunning();
}

bool readAndProcessLiveViewFrameForController() {
  const int readLen = wifiPreview.readFrame(streamReadBuffer, sizeof(streamReadBuffer));
  if (readLen > 0) {
    lastLiveViewActivityAt = millis();
    wifiPreview.processFrameData(streamReadBuffer, static_cast<size_t>(readLen));
  } else if (readLen < 0) {
    Serial.printf("LiveView: read failed: %s\n", wifiPreview.lastError().c_str());
    return false;
  }
  return true;
}

void logPreviewStatsForController() {
  wifiPreview.logStatsIfDue(millis());
  previewFrameBuffer.syncStreamStats(mjpeg.frames(), mjpeg.droppedFrames(), mjpeg.currentLength());
  previewFrameBuffer.logStatsIfDue(millis());
}

uint32_t lastFrameAtForController() {
  return lastFrameAt;
}

uint32_t lastLiveViewActivityAtForController() {
  return lastLiveViewActivityAt;
}

bool reasonRequiresBleRescan(const char* reason) {
  if (reason == nullptr) {
    return !bleCamera.isConnected();
  }
  const String text(reason);
  return !bleCamera.isConnected() || text.indexOf("BLE disconnected") >= 0 || text.indexOf("BLE not ready") >= 0;
}

void disconnectWifiLiveViewToBleReady(const char* reason) {
  closeLiveView(reason != nullptr ? reason : "BLE_READY reset");
  wifiPreview.disconnectWifi();
  if (bleCamera.isConnected()) {
    setCameraFlowState(CameraFlowState::BleReady, reason != nullptr ? reason : "BLE still connected");
  } else {
    setCameraFlowState(CameraFlowState::BleScan, reason != nullptr ? reason : "BLE lost");
  }
}

void disconnectAllTransportsToBleScan(const char* reason) {
  closeLiveView(reason != nullptr ? reason : "flow reset");
  wifiPreview.disconnectWifi();
  bleCamera.disconnect();
  setCameraFlowState(CameraFlowState::BleScan, reason);
}

void resetBleStackBeforeScanAfterLinkLoss(const char* reason) {
  Serial.printf("BLE recovery: reset stack (%s)\n", reason != nullptr ? reason : "link lost");
  showStatusIfChanged("BLE stack reset", "Camera link lost", preferredBleName(), "Scanning soon", true);
  bleCamera.resetStack();
  delay(BLE_RECOVERY_STACK_RESET_GRACE_MS);
  yield();
}

void delayAndYield(uint32_t delayMs) {
  delay(delayMs);
  yield();
}

void disconnectWifiForController() {
  wifiPreview.disconnectWifi();
}

void clearBleDisconnectReasonForController() {
  bleCamera.clearDisconnectReason();
}

bool connectCachedWifiFromProfileForController() {
  if (WIFI_CACHED_CONNECT_GRACE_MS > 0) {
    Serial.printf("WiFi cache: waiting %lums for camera AP before cached connect\n",
                  static_cast<unsigned long>(WIFI_CACHED_CONNECT_GRACE_MS));
    delay(WIFI_CACHED_CONNECT_GRACE_MS);
    yield();
  }
  Serial.printf("WiFi cache: trying cached params ssid='%s' bssid='%s' channel=%u short_timeout=%lums\n",
                identifierForLog(cameraProfile.wifi.ssid, "<redacted-ssid>").c_str(),
                identifierForLog(cameraProfile.wifi.bssid, "<redacted-bssid>").c_str(),
                static_cast<unsigned>(cameraProfile.wifi.channel),
                static_cast<unsigned long>(WIFI_CACHED_CONNECT_TIMEOUT_MS));
  return connectWifiFromProfile(true, true, WIFI_CACHED_CONNECT_TIMEOUT_MS, false);
}

void onCachedWifiConnectedForController() {
  saveConnectedWifiBssidToCache("cached connect");
  scheduleWifiCacheRefresh();
}

void onCachedWifiConnectFailedForController() {
  Serial.println("WiFi cache: cached connect failed; reading fresh BLE params");
}

bool readFreshWifiCredentialsForController() {
  const rvf::Result wifiCredentialsResult = bleCamera.waitForWifiCredentials(pendingFreshWifiCredentials, RICOH_BLE_WIFI_CREDENTIAL_WAIT_MS);
  if (wifiCredentialsResult.failed()) {
    showStatusIfChanged("BLE WiFi params", bleCamera.lastError(), "Back to BLE_READY", "", true);
    return false;
  }
  return true;
}

void applyFreshWifiCredentialsForController() {
  applyBleWifiCredentials(pendingFreshWifiCredentials, "fresh BLE", false);
}

bool connectFreshWifiFromProfileForController() {
  return connectWifiFromProfile(true, true);
}

void onFreshWifiConnectedForController() {
  saveConnectedWifiBssidToCache("fresh BLE connect");
}

rvf::AppFlowActions makeAppFlowActions() {
  rvf::AppFlowActions actions;
  actions.cameraSleepGuardBlocksFlow = cameraSleepGuardBlocksFlow;
  actions.runBleDiscovery = runBleDiscoveryAtBoot;
  actions.cameraSleepGuardActive = cameraSleepGuardActive;
  actions.activateCameraWifiOverBle = activateCameraWifiOverBle;
  actions.disconnectWifi = disconnectWifiForController;
  actions.clearBleDisconnectReason = clearBleDisconnectReasonForController;
  actions.hasUsableCachedWifiCredentials = hasUsableCachedWifiCredentials;
  actions.connectCachedWifiFromProfile = connectCachedWifiFromProfileForController;
  actions.onCachedWifiConnected = onCachedWifiConnectedForController;
  actions.onCachedWifiConnectFailed = onCachedWifiConnectFailedForController;
  actions.readFreshWifiCredentials = readFreshWifiCredentialsForController;
  actions.applyFreshWifiCredentials = applyFreshWifiCredentialsForController;
  actions.connectFreshWifiFromProfile = connectFreshWifiFromProfileForController;
  actions.onFreshWifiConnected = onFreshWifiConnectedForController;
  actions.isWifiConnected = wifiStillConnectedForController;
  actions.fetchCameraProps = fetchCameraPropsForController;
  actions.onHttpProbeSucceeded = onHttpProbeSucceededForController;
  actions.onHttpProbeFailed = onHttpProbeFailedForController;
  actions.showStartingLiveView = showStartingLiveViewForController;
  actions.openLiveView = openLiveViewForController;
  actions.onLiveViewOpened = onLiveViewOpenedForController;
  actions.onLiveViewOpenFailed = onLiveViewOpenFailedForController;
  actions.isBleConnected = bleStillConnectedForWifi;
  actions.consumePowerOffNotification = consumeCameraPowerOffNotification;
  actions.consumePowerOffDisconnect = consumeCameraPowerOffDisconnect;
  actions.disconnectWifiLiveViewToBleReady = disconnectWifiLiveViewToBleReady;
  actions.disconnectAllTransportsToBleScan = disconnectAllTransportsToBleScan;
  actions.cameraRecoveryInProgress = cameraRecoveryInProgressForController;
  actions.setCameraRecoveryInProgress = setCameraRecoveryInProgressForController;
  actions.reasonRequiresBleRescan = reasonRequiresBleRescan;
  actions.showRecoveryBleReadyRetry = showRecoveryBleReadyRetryForController;
  actions.showRecoveryBleScan = showRecoveryBleScanForController;
  actions.resetBleStackBeforeScanAfterLinkLoss = resetBleStackBeforeScanAfterLinkLoss;
  actions.shortRecoveryDelay = shortRecoveryDelayForController;
  actions.onRecoveryGuardBlocked = onRecoveryGuardBlockedForController;
  actions.onRecoveryFinished = onRecoveryFinishedForController;
  actions.requestManualCameraWake = requestManualCameraWakeForController;
  actions.shutterReady = shutterReadyForController;
  actions.showShutterBleNotReady = showShutterBleNotReadyForController;
  actions.shoot = shootForController;
  actions.onShutterOk = onShutterOkForController;
  actions.onShutterFailed = onShutterFailedForController;
  actions.previewKeptAfterShutterFailure = previewKeptAfterShutterFailureForController;
  actions.focusReady = focusReadyForController;
  actions.showFocusUnavailable = showFocusUnavailableForController;
  actions.focus = focusForController;
  actions.onFocusOk = onFocusOkForController;
  actions.onFocusFailed = onFocusFailedForController;
  actions.showCameraSleepGuardStatus = showCameraSleepGuardStatusForController;
  actions.previewStreamRunning = previewStreamRunningForController;
  actions.readAndProcessLiveViewFrame = readAndProcessLiveViewFrameForController;
  actions.logPreviewStats = logPreviewStatsForController;
  actions.delayAndYield = delayAndYield;
  actions.lastFrameAt = lastFrameAtForController;
  actions.lastLiveViewActivityAt = lastLiveViewActivityAtForController;
  actions.lastCameraRecoveryAt = lastCameraRecoveryAtForController;
  actions.setLastCameraRecoveryAt = setLastCameraRecoveryAtForController;
  actions.liveviewEnabled = liveviewEnabled;
  actions.wifiOpenAttempts = WIFI_OPEN_ATTEMPTS;
  actions.retryDelayMs = BLE_CONNECT_RETRY_DELAY_MS;
  actions.bleScanRetryIntervalMs = BLE_SCAN_RETRY_INTERVAL_MS;
  actions.liveViewStallTimeoutMs = LIVEVIEW_STALL_TIMEOUT_MS;
  return actions;
}

void refreshPropsIfDue(bool force = false) {
  const uint32_t now = millis();
  if (!force && cameraProps.ok && (now - lastPropsAt) < PROPS_REFRESH_INTERVAL_MS) {
    return;
  }
  if (!grWifi.isConnected()) {
    return;
  }

  CameraProps nextProps;
  if (wifiPreview.fetchProps(nextProps, PROPS_TIMEOUT_MS).ok()) {
    cameraProps = nextProps;
    lastPropsAt = now;
  } else if (force) {
    Serial.printf("HTTP: props refresh failed: %s\n", wifiPreview.lastError().c_str());
  }
}

void updateFps() {
  const uint32_t now = millis();
  fpsWindowFrames++;
  if (fpsWindowStart == 0) {
    fpsWindowStart = now;
  }
  const uint32_t elapsed = now - fpsWindowStart;
  if (elapsed >= 1000) {
    currentFps = (fpsWindowFrames * 1000.0f) / static_cast<float>(elapsed);
    fpsWindowFrames = 0;
    fpsWindowStart = now;
  }
}

void onJpegFrame(const uint8_t* data, size_t len, void*) {
  lastFrameAt = millis();
  decodedFrames++;
  updateFps();
  previewFrameBuffer.recordFrame(len);

  const uint32_t renderStartMs = millis();
  if (!decoder.drawFrame(ui.getCanvas(), data, len)) {
    Serial.printf("JPEG decode failed len=%u err=%s\n", static_cast<unsigned>(len), decoder.lastError().c_str());
    wifiPreview.recordRenderedFrame(decoder.lastDecodeMs(), millis() - renderStartMs);
  } else {
    if (DRAW_LIVE_OVERLAY) {
      ui.drawOverlay(grWifi.statusText(),
                     wifiPreview.isPreviewRunning() ? "LIVE" : "IDLE",
                     cameraProps.model,
                     cameraProps.battery,
                     currentFps,
                     grWifi.rssi(),
                     decodedFrames,
                     mjpeg.droppedFrames());
    }
    ui.pushCanvas();
    wifiPreview.recordRenderedFrame(decoder.lastDecodeMs(), millis() - renderStartMs);
  }
  lastFrameAt = millis();
}

void resetBlePairingFromKey2() {
  static bool resettingPairing = false;
  if (resettingPairing) {
    return;
  }
  resettingPairing = true;
  cameraRecoveryInProgress = true;

  Serial.println("BLE pairing reset: Button B / KEY2 long press");
  showStatusIfChanged("Reset pairing", "Clearing BLE...", "", "", true);

  closeLiveView("Reset pairing");
  wifiPreview.disconnectWifi();
  bleCamera.disconnect();
  clearCameraSleepGuard("Reset pairing");

  const bool profileCleared = profileStore.clearBlePairing();
  Serial.printf("Profile: BLE pairing keys cleared ok=%d\n", profileCleared ? 1 : 0);

  const String cameraIp = cameraProfile.wifi.cameraIp.length() > 0 ? cameraProfile.wifi.cameraIp : String(GR_HOST);
  cameraProfile = CameraProfile{};
  cameraProfile.wifi.cameraIp = cameraIp;
  wifiPreview.setEndpoint(cameraProfile.wifi.cameraIp.c_str(), GR_PORT);
  pendingFreshWifiCredentials = RicohBleWifiCredentials{};
  wifiCacheRefreshPending = false;
  cameraProps = CameraProps{};
  pendingCameraProps = CameraProps{};
  lastPropsAt = 0;
  liveviewEnabled = true;

  const rvf::Result deleteBondsResult = bleCamera.deleteAllBonds();
  if (deleteBondsResult.failed()) {
    Serial.printf("BLE pairing reset: NimBLE bond delete failed: %s\n", bleCamera.lastError().c_str());
  }
  bleCamera.clearDisconnectReason();
  bleCamera.resetStack(true);

  showStatusIfChanged("Scanning GR BLE", "Pairing mode", "", "", true);
  setCameraFlowState(CameraFlowState::BleScan, "Reset pairing");
  lastFrameAt = millis();
  lastLiveViewActivityAt = lastFrameAt;
  lastCameraRecoveryAt = 0;
  cameraRecoveryInProgress = false;
  resettingPairing = false;
}

void requestManualCameraWake(const char* source) {
  const char* wakeSource = source != nullptr ? source : "manual wake";
  const bool clearedCooldown = cameraSleepGuardCooldownActive();
  clearCameraSleepGuard(wakeSource);
  cameraManualWakeOverride = true;
  liveviewEnabled = true;
  closeLiveView(wakeSource);
  wifiPreview.disconnectWifi();
  bleCamera.disconnect();
  setCameraFlowState(CameraFlowState::BleScan, wakeSource);
  showStatusIfChanged("Manual wake", "Resetting BLE...", preferredBleName(), "", true);

  Serial.printf("BLE guard: manual wake BLE stack rebuild (%s) cooldown_cleared=%u\n",
                wakeSource,
                clearedCooldown ? 1U : 0U);
  bleCamera.resetStack(true);
  delay(BLE_MANUAL_WAKE_REINIT_SETTLE_MS);
  yield();

  showStatusIfChanged("Manual wake", "Reconnecting...", preferredBleName(), "", true);
  const bool online = appController.runCameraFlowOnce(makeAppFlowActions(), millis());
  cameraManualWakeOverride = false;
  lastFrameAt = millis();
  lastCameraRecoveryAt = online ? millis() : 0;
}

void shutdownStickS3() {
  static bool shuttingDown = false;
  if (shuttingDown) {
    return;
  }
  shuttingDown = true;
  cameraRecoveryInProgress = true;

  Serial.println("Power: shutdown requested");
  closeLiveView("power off");
  wifiPreview.disconnectWifi();
  bleCamera.disconnect();

  ui.showBoot("Release PWR...");
  const uint32_t startMs = millis();
  while (isStickPowerButtonPressed() && (millis() - startMs) < POWER_BUTTON_RELEASE_WAIT_MS) {
    M5.update();
    delay(20);
    yield();
  }

  ui.showBoot("Power off...");
  delay(200);
  if (stickPowerReady) {
    Serial.println("Power: M5PM1 shutdown command");
    Serial.flush();
    const m5pm1_err_t err = stickPower.shutdown();
    if (err != M5PM1_OK) {
      Serial.printf("Power: M5PM1 shutdown failed err=%d; fallback to M5Unified\n", static_cast<int>(err));
      Serial.flush();
    }
    delay(300);
  }
  M5.Power.powerOff();
  while (true) {
    delay(1000);
  }
}

void handleButtons() {
  const ButtonEvents events = buttons.poll();
  const rvf::UserCommand command = rvf::ButtonInput::commandFromEvents(events);

  if (command == rvf::UserCommand::PowerOff || pollStickPowerHold()) {
    shutdownStickS3();
    return;
  }

  if (command == rvf::UserCommand::ResetPairing) {
    resetBlePairingFromKey2();
    return;
  }

  if (command == rvf::UserCommand::Shoot) {
    lastShutterButtonDetectedAt = events.sampledAtMs != 0 ? events.sampledAtMs : millis();
    lastShutterButtonPollGapMs = events.pollGapMs;
    Serial.printf("BUTTON_A_DETECTED,profile=%s,poll_gap_upper_ms=%lu,uptime_ms=%lu\n",
                  activeRicohProtocolProfile().id,
                  static_cast<unsigned long>(lastShutterButtonPollGapMs),
                  static_cast<unsigned long>(lastShutterButtonDetectedAt));
    if (!activeRicohProtocolProfile().capabilities.shutter) {
      Serial.printf("Button A: shutter disabled for unverified profile=%s\n",
                    activeRicohProtocolProfile().id);
      showStatusIfChanged("GR III LiveView",
                          "Shutter disabled",
                          "Protocol unverified",
                          "Preview kept",
                          true);
      return;
    }
    appController.handleUserCommand(makeAppFlowActions(), command);
    return;
  }

  if (command == rvf::UserCommand::Focus) {
    Serial.printf("BUTTON_B_DETECTED,profile=%s,uptime_ms=%lu\n",
                  activeRicohProtocolProfile().id,
                  static_cast<unsigned long>(events.sampledAtMs));
    appController.handleUserCommand(makeAppFlowActions(), command);
  }
}

const char* appEventTypeName(rvf::AppEventType type) {
  switch (type) {
    case rvf::AppEventType::None: return "None";
    case rvf::AppEventType::BootCompleted: return "BootCompleted";
    case rvf::AppEventType::BleScanStarted: return "BleScanStarted";
    case rvf::AppEventType::BleDeviceFound: return "BleDeviceFound";
    case rvf::AppEventType::BleConnected: return "BleConnected";
    case rvf::AppEventType::BleDisconnected: return "BleDisconnected";
    case rvf::AppEventType::CameraPowerOn: return "CameraPowerOn";
    case rvf::AppEventType::CameraPowerOff: return "CameraPowerOff";
    case rvf::AppEventType::CameraPowerUnknown: return "CameraPowerUnknown";
    case rvf::AppEventType::WifiActivationRequested: return "WifiActivationRequested";
    case rvf::AppEventType::WifiConnected: return "WifiConnected";
    case rvf::AppEventType::WifiDisconnected: return "WifiDisconnected";
    case rvf::AppEventType::HttpProbeSucceeded: return "HttpProbeSucceeded";
    case rvf::AppEventType::HttpProbeFailed: return "HttpProbeFailed";
    case rvf::AppEventType::PreviewStarted: return "PreviewStarted";
    case rvf::AppEventType::PreviewStopped: return "PreviewStopped";
    case rvf::AppEventType::PreviewTimeout: return "PreviewTimeout";
    case rvf::AppEventType::ButtonShortPress: return "ButtonShortPress";
    case rvf::AppEventType::ButtonLongPress: return "ButtonLongPress";
    case rvf::AppEventType::ShutterPressed: return "ShutterPressed";
    case rvf::AppEventType::ErrorRaised: return "ErrorRaised";
  }
  return "Unknown";
}

rvf::SystemHealthSnapshot makeSystemHealthSnapshot() {
  rvf::SystemHealthSnapshot snapshot;
  snapshot.appState = appController.state();
  snapshot.bleConnected = bleCamera.isConnected();
  snapshot.wifiConnected = grWifi.isConnected();
  snapshot.previewRunning = wifiPreview.isPreviewRunning();
  snapshot.liveviewEnabled = liveviewEnabled;
  snapshot.cameraSleepGuardActive = cameraSleepGuardActive();
  snapshot.cameraRecoveryInProgress = cameraRecoveryInProgress;
  snapshot.lastFrameAt = lastFrameAt;
  snapshot.lastLiveViewActivityAt = lastLiveViewActivityAt;
  snapshot.liveViewStallTimeoutMs = LIVEVIEW_STALL_TIMEOUT_MS;
  return snapshot;
}

void serviceSystemSupervisor(uint32_t nowMs) {
  rvf::AppMessage message;
  if (!systemSupervisor.check(nowMs, makeSystemHealthSnapshot(), message)) {
    return;
  }

  Serial.printf("Supervisor: event=%s state=%s code=%d detail=%s\n",
                appEventTypeName(message.type),
                rvf::appStateName(appController.state()),
                message.code,
                message.detail != nullptr ? message.detail : "");
}

void updateStatusUiIfDue() {
  const uint32_t now = millis();
  if ((now - lastStatusAt) < UI_STATUS_INTERVAL_MS) {
    return;
  }
  lastStatusAt = now;

  if (cameraSleepGuardActive()) {
    showCameraSleepGuardStatus(false);
    return;
  }

  if (!wifiPreview.isPreviewRunning()) {
    showStatusIfChanged(grWifi.statusText(),
                        liveviewEnabled ? grWifi.localIPString() : "Preview paused",
                        cameraProps.model,
                        cameraProps.battery);
  }
}

void runAppTick() {
  const uint32_t now = millis();
  const rvf::AppTickPlan tickPlan = appController.planTick(now);

  if (tickPlan.handleButtons) {
    handleButtons();
  }
  const uint32_t controllerNow = millis();
  const rvf::AppFlowActions actions = makeAppFlowActions();
  if (tickPlan.serviceCameraFlow) {
    appController.serviceCameraFlowIfNeeded(actions, controllerNow);
  }
  if (tickPlan.monitorWifi) {
    appController.monitorWifi(actions);
  }
  if (tickPlan.refreshProps) {
    refreshPropsIfDue();
  }
  if (tickPlan.monitorLiveView) {
    appController.monitorLiveView(actions, controllerNow);
  }
  serviceSystemSupervisor(millis());
  if (tickPlan.refreshWifiCache) {
    refreshWifiCacheIfDue();
  }
  if (tickPlan.updateStatusUi) {
    updateStatusUiIfDue();
  }
  refreshStickBatteryLevelIfDue();
  delay(1);
}

}  // namespace

void setup() {
  Serial.begin(rvf::AppConfig::SerialPort::kBaud);
  appController.begin(CameraFlowState::BleScan);
  systemSupervisor.begin(millis());

  ui.begin();
  buttons.begin();
  waitForSerialConsole();
  beginStickPower();
  refreshStickBatteryLevelIfDue(true);
#ifdef RICOH_CAMERA_PROFILE_RUNTIME
  chooseCameraGenerationAtBoot();
  profileStore.selectGeneration(activeRicohProtocolProfile().generation);
#else
  profileStore.selectGeneration(activeRicohProtocolProfile().generation);
#endif
  ui.setCameraTitle(activeRicohProtocolProfile().generation == RicohCameraGeneration::Gr3
                        ? "GR III"
                        : "GR IV");
  ui.showBoot(activeRicohProtocolProfile().generation == RicohCameraGeneration::Gr3
                  ? "GR III booting..."
                  : rvf::AppConfig::Ui::kBootMessage);
  Serial.printf("Protocol: active profile=%s target='%s' wlan_uuid=%d power=%d shutter=%d\n",
                activeRicohProtocolProfile().id,
                activeRicohProtocolProfile().displayName,
                activeRicohProtocolProfile().capabilities.wlanByUuid ? 1 : 0,
                activeRicohProtocolProfile().capabilities.powerState ? 1 : 0,
                activeRicohProtocolProfile().capabilities.shutter ? 1 : 0);
  ricohBle.setServiceCallback(serviceButtonsDuringBleOperation);
  decoder.begin();
  grWifi.begin();

  applyDefaultProfile();

  if (!psramFound()) {
    LOGLINE_W("MEM", "PSRAM not found; JPEG buffer allocation may fail");
    ui.showError("PSRAM not found");
  }

  rvf::PreviewFrameBufferStorage frameBufferStorage = rvf::PreviewFrameBufferStorage::Psram;
  frameBuffer = static_cast<uint8_t*>(heap_caps_malloc(rvf::AppConfig::Buffer::kFrameBufferSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (frameBuffer == nullptr) {
    frameBufferStorage = rvf::PreviewFrameBufferStorage::InternalRam;
    frameBuffer = static_cast<uint8_t*>(heap_caps_malloc(rvf::AppConfig::Buffer::kFrameBufferSize, MALLOC_CAP_8BIT));
  }
  if (frameBuffer == nullptr) {
    LOGLINE_E("MEM", "Failed to allocate JPEG frame buffer");
    ui.showError("Frame buffer alloc failed");
    while (true) {
      delay(1000);
    }
  }

  if (!previewFrameBuffer.attach(frameBuffer, rvf::AppConfig::Buffer::kFrameBufferSize, frameBufferStorage)) {
    LOGLINE_E("FRAME", "Failed to attach JPEG frame buffer");
    ui.showError("Frame buffer attach failed");
    while (true) {
      delay(1000);
    }
  }
  mjpeg.begin(previewFrameBuffer.data(), previewFrameBuffer.capacity(), onJpegFrame, nullptr);

  setupCameraFlowActive = true;
  const bool startupOnline = appController.runCameraFlowOnce(makeAppFlowActions(), millis());
  setupCameraFlowActive = false;
  lastCameraRecoveryAt = startupOnline ? millis() : 0;
  lastFrameAt = millis();
  lastLiveViewActivityAt = lastFrameAt;
  lastStatusAt = 0;
}

void loop() {
  runAppTick();
}
