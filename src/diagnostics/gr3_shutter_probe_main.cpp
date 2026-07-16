#include <Arduino.h>
#include <M5Unified.h>

#include "config.h"
#include "ricoh_ble_client.h"

namespace {

constexpr uint32_t kSerialWaitMs = 10000;
constexpr uint32_t kShutterHoldMs = 2000;
RicohBleClient camera;
bool probeRunning = false;
bool armed = false;
bool shotAttempted = false;
bool pairingPromptShown = false;
String pairingDigits;

void showStatus(const char* line1, const char* line2 = "", const char* line3 = "") {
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

bool readAndArm() {
  RicohGr3ControlProbeResult state;
  if (!camera.probeGr3ControlSurface(state)) {
    Serial.printf("GR3SHUTTER_STATE,status=read_failed,error=%s\n",
                  camera.lastError().c_str());
    armed = false;
    return false;
  }

  Serial.printf("GR3SHUTTER_STATE,power_valid=%u,power=%u,mode_valid=%u,mode=%u,operation_request_write=%u\n",
                state.cameraPowerValueValid ? 1U : 0U,
                static_cast<unsigned>(state.cameraPowerValue),
                state.operationModeValueValid ? 1U : 0U,
                static_cast<unsigned>(state.operationModeValue),
                state.operationRequestWritable ? 1U : 0U);
  armed = state.cameraPowerValueValid && state.cameraPowerValue == 0x01 &&
          state.operationModeValueValid && state.operationModeValue == 0x00 &&
          state.operationRequestWritable;
  if (armed) {
    showStatus("GR III shutter probe", "ARMED: one AF photo", "Hold A for 2 seconds");
  } else {
    showStatus("Shutter probe blocked", "Use normal capture view", "Press A to recheck");
  }
  return armed;
}

void connectAndPrepare() {
  if (probeRunning || shotAttempted) {
    return;
  }
  probeRunning = true;
  armed = false;

  Serial.println();
  Serial.println("GR3SHUTTER_BEGIN,schema=1,target=RICOH_GR_III,firmware=2.00");
  Serial.println("SAFETY,max_writes=1,requires_power_on=1,requires_capture_mode=1,requires_hold_ms=2000");
  showStatus("GR III shutter probe", "Scanning BLE...", "No automatic photo");

  const RicohBleDeviceInfo device = camera.scanForCamera(String(), String(), 15);
  if (!device.found || !device.connectable) {
    Serial.printf("GR3SHUTTER_END,status=scan_failed,error=%s\n", camera.lastError().c_str());
    showStatus("Shutter probe failed", "Camera not found", "Press A to retry");
    probeRunning = false;
    return;
  }

  RicohBleConnectOptions options;
  options.timeoutMs = 10000;
  options.securityWaitMs = 60000;
  options.preConnectDelayMs = BLE_SCAN_TO_CONNECT_DELAY_MS;
  options.exchangeMtu = true;
  options.requireAuthentication = true;
  options.requireBond = true;
  showStatus("GR III shutter probe", "Connecting BLE...", "Check camera screen");
  if (!camera.connect(device, options)) {
    Serial.printf("GR3SHUTTER_END,status=connect_failed,error=%s\n", camera.lastError().c_str());
    showStatus("Shutter probe failed", "BLE connect error", "Press A to retry");
    probeRunning = false;
    return;
  }

  readAndArm();
  probeRunning = false;
}

void attemptOneShot() {
  if (!armed || shotAttempted || probeRunning) {
    return;
  }
  probeRunning = true;
  armed = false;
  shotAttempted = true;
  showStatus("GR III shutter probe", "Rechecking state...", "One write maximum");

  const bool shotOk = camera.shootGr3Probe(true);
  Serial.printf("GR3SHUTTER_END,status=%s,error=%s\n",
                shotOk ? "write_ok" : "write_blocked_or_failed",
                shotOk ? "none" : camera.lastError().c_str());
  camera.disconnect();
  showStatus(shotOk ? "Shutter write complete" : "Shutter write blocked",
             shotOk ? "Did camera take photo?" : "No shutter request sent",
             "Power cycle to retry");
  probeRunning = false;
}

}  // namespace

void setup() {
  const auto config = M5.config();
  M5.begin(config);
  M5.Display.setRotation(1);
  M5.BtnA.setHoldThresh(kShutterHoldMs);

  Serial.begin(115200);
  const uint32_t serialWaitStart = millis();
  while (!Serial && (millis() - serialWaitStart) < kSerialWaitMs) {
    delay(20);
  }
  delay(500);

  camera.begin();
  camera.setServiceCallback(servicePairingInput);
  Serial.println("GR III Ver.2.00 controlled shutter diagnostic");
  Serial.println("Existing BLE bonds are preserved; no automatic shutter write.");
  connectAndPrepare();
}

void loop() {
  M5.update();
  if (armed && M5.BtnA.wasHold()) {
    attemptOneShot();
  } else if (!armed && !shotAttempted && M5.BtnA.wasClicked()) {
    camera.disconnect();
    connectAndPrepare();
  }
  delay(20);
}
