#include <Arduino.h>
#include <M5Unified.h>

#include "config.h"
#include "ricoh_ble_client.h"

namespace {

constexpr uint32_t kSerialWaitMs = 10000;
constexpr uint32_t kPollIntervalMs = 350;
constexpr uint32_t kHeartbeatIntervalMs = 5000;

RicohBleClient camera;
bool pairingPromptShown = false;
String pairingDigits;
uint32_t lastPollAt = 0;
uint32_t lastLogAt = 0;
bool lastPowerValid = false;
bool lastModeValid = false;
bool disconnectLogged = false;
uint8_t lastPower = 0xFF;
uint8_t lastMode = 0xFF;

void showStatus(const char* line1, const String& line2 = String(), const String& line3 = String()) {
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setTextSize(1);
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.setCursor(6, 12);
  M5.Display.println(line1);
  M5.Display.setCursor(6, 34);
  M5.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
  M5.Display.println(line2);
  M5.Display.setCursor(6, 56);
  M5.Display.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  M5.Display.println(line3);
}

void erasePairingDigits() {
  for (size_t i = 0; i < pairingDigits.length(); ++i) {
    pairingDigits.setCharAt(i, '\0');
  }
  pairingDigits = String();
}

bool servicePairingInput() {
  M5.update();
  if (!camera.pairingPasskeyRequested()) {
    pairingPromptShown = false;
    return false;
  }

  if (!pairingPromptShown) {
    showStatus("GR III pairing", "Enter camera code", "Six digits via USB");
    pairingPromptShown = true;
  }

  while (Serial.available()) {
    const char c = static_cast<char>(Serial.read());
    if (c == '\r' || c == '\n') {
      if (pairingDigits.length() == 6) {
        const uint32_t passkey = static_cast<uint32_t>(pairingDigits.toInt());
        erasePairingDigits();
        const bool accepted = camera.submitPairingPasskey(passkey);
        Serial.printf("PAIRING_CODE_SUBMITTED,status=%s,error=%s\n",
                      accepted ? "ok" : "failed",
                      accepted ? "none" : camera.lastError().c_str());
      } else if (pairingDigits.length() > 0) {
        erasePairingDigits();
        Serial.println("PAIRING_CODE_INVALID,expected=6_decimal_digits");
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
      erasePairingDigits();
      Serial.println("PAIRING_CODE_INVALID,expected=6_decimal_digits");
    }
  }
  return false;
}

bool connectMonitor() {
  camera.disconnect();
  showStatus("GR III state monitor", "Scanning BLE...", "Read only");

  const RicohBleDeviceInfo device = camera.scanForCamera(String(), String(), 15);
  if (!device.found || !device.connectable) {
    Serial.printf("GR3STATE_END,status=scan_failed,error=%s\n", camera.lastError().c_str());
    showStatus("State monitor failed", "Camera not found", "Press Stick A to retry");
    return false;
  }

  RicohBleConnectOptions options;
  options.timeoutMs = 10000;
  options.securityWaitMs = 60000;
  options.preConnectDelayMs = BLE_SCAN_TO_CONNECT_DELAY_MS;
  options.exchangeMtu = true;
  options.requireAuthentication = true;
  options.requireBond = true;
  showStatus("GR III state monitor", "Connecting BLE...", "No Wi-Fi / no shutter");
  if (!camera.connect(device, options)) {
    Serial.printf("GR3STATE_END,status=connect_failed,error=%s\n", camera.lastError().c_str());
    showStatus("State monitor failed", "BLE connect error", "Press Stick A to retry");
    return false;
  }

  lastPowerValid = false;
  lastModeValid = false;
  lastPower = 0xFF;
  lastMode = 0xFF;
  disconnectLogged = false;
  lastPollAt = 0;
  lastLogAt = 0;
  if (!camera.enableGr3ControlProbeNotifications()) {
    Serial.printf("GR3STATE_NOTIFY_SUBSCRIBE,status=failed,error=%s\n",
                  camera.lastError().c_str());
  } else {
    Serial.println("GR3STATE_NOTIFY_SUBSCRIBE,status=ok");
  }
  Serial.println("GR3STATE_READY,actions=capture_then_playback_then_capture_then_power_off");
  showStatus("GR III state monitor", "Operate the CAMERA", "Playback / capture / off");
  return true;
}

void pollState() {
  const uint32_t now = millis();
  if (now - lastPollAt < kPollIntervalMs) {
    return;
  }
  lastPollAt = now;

  int notifiedPower = -1;
  int notifiedMode = -1;
  if (camera.consumeGr3ControlProbeNotifications(notifiedPower, notifiedMode)) {
    Serial.printf("GR3STATE_NOTIFY,power=%d,mode=%d,uptime_ms=%lu\n",
                  notifiedPower,
                  notifiedMode,
                  static_cast<unsigned long>(now));
  }

  if (!camera.isConnected()) {
    if (!disconnectLogged) {
      const int reason = camera.consumeDisconnectReason();
      Serial.printf("GR3STATE_DISCONNECTED,reason=%d,uptime_ms=%lu\n",
                    reason,
                    static_cast<unsigned long>(now));
      showStatus("GR III disconnected", String("Reason ") + reason, "Leave camera off");
      disconnectLogged = true;
    }
    return;
  }

  RicohGr3ControlProbeResult result;
  if (!camera.probeGr3ControlSurface(result)) {
    Serial.printf("GR3STATE_READ_FAILED,error=%s,uptime_ms=%lu\n",
                  camera.lastError().c_str(),
                  static_cast<unsigned long>(now));
    return;
  }

  const bool changed =
      result.cameraPowerValueValid != lastPowerValid ||
      result.operationModeValueValid != lastModeValid ||
      (result.cameraPowerValueValid && result.cameraPowerValue != lastPower) ||
      (result.operationModeValueValid && result.operationModeValue != lastMode);
  const bool heartbeat = now - lastLogAt >= kHeartbeatIntervalMs;
  if (changed || heartbeat) {
    Serial.printf("GR3STATE_SAMPLE,power_valid=%u,power=%u,mode_valid=%u,mode=%u,changed=%u,uptime_ms=%lu\n",
                  result.cameraPowerValueValid ? 1U : 0U,
                  static_cast<unsigned>(result.cameraPowerValue),
                  result.operationModeValueValid ? 1U : 0U,
                  static_cast<unsigned>(result.operationModeValue),
                  changed ? 1U : 0U,
                  static_cast<unsigned long>(now));
    lastLogAt = now;
  }

  lastPowerValid = result.cameraPowerValueValid;
  lastModeValid = result.operationModeValueValid;
  lastPower = result.cameraPowerValue;
  lastMode = result.operationModeValue;

  const String stateLine = String("Power ") +
                           (lastPowerValid ? String(lastPower) : String("?")) +
                           "  Mode " +
                           (lastModeValid ? String(lastMode) : String("?"));
  showStatus("GR III state monitor", stateLine, "Playback / capture / off");
}

}  // namespace

void setup() {
  const auto config = M5.config();
  M5.begin(config);
  M5.Display.setRotation(1);

  Serial.begin(115200);
  const uint32_t serialWaitStart = millis();
  while (!Serial && millis() - serialWaitStart < kSerialWaitMs) {
    delay(20);
  }
  delay(500);

  camera.begin();
  camera.setServiceCallback(servicePairingInput);
  Serial.println("GR3STATE_BEGIN,schema=1,target=RICOH_GR_III,firmware=2.00");
  Serial.println("SAFETY,camera_characteristic_writes=0,cccd_subscriptions=2,wifi_activation=0,shutter_requests=0,poll_ms=350");
  connectMonitor();
}

void loop() {
  M5.update();
  if (!camera.isConnected() && M5.BtnA.wasClicked()) {
    connectMonitor();
  }
  pollState();
  delay(10);
}
