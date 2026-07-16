#include <Arduino.h>
#include <M5Unified.h>

#include "config.h"
#include "ricoh_ble_client.h"

namespace {

constexpr uint32_t kSerialWaitMs = 10000;
RicohBleClient camera;
bool probeRunning = false;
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

void printPropertyResult(const char* name,
                         bool present,
                         bool readable,
                         bool writable,
                         bool notifiable,
                         bool valueValid,
                         uint8_t value) {
  Serial.printf("GR3CTRL_CHARACTERISTIC,name=%s,present=%u,read=%u,write=%u,notify=%u,value_status=%s",
                name,
                present ? 1U : 0U,
                readable ? 1U : 0U,
                writable ? 1U : 0U,
                notifiable ? 1U : 0U,
                valueValid ? "ok" : "not_read");
  if (valueValid) {
    Serial.printf(",value=%u", static_cast<unsigned>(value));
  }
  Serial.println();
}

void runProbe() {
  if (probeRunning) {
    return;
  }
  probeRunning = true;

  Serial.println();
  Serial.println("GR3CTRL_BEGIN,schema=1,target=RICOH_GR_III,firmware=2.00");
  Serial.println("SAFETY,gatt_writes=0,shutter_requests=0,reads=camera_power_or_operation_mode");
  showStatus("GR III control probe", "Scanning BLE...", "Read only; no shutter");

  const RicohBleDeviceInfo device = camera.scanForCamera(String(), String(), 15);
  if (!device.found || !device.connectable) {
    Serial.printf("GR3CTRL_END,status=scan_failed,error=%s\n", camera.lastError().c_str());
    showStatus("Control probe failed", "Camera not found", "Press A to retry");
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
  showStatus("GR III control probe", "Connecting BLE...", "Check camera screen");
  if (!camera.connect(device, options)) {
    Serial.printf("GR3CTRL_END,status=connect_failed,error=%s\n", camera.lastError().c_str());
    showStatus("Control probe failed", "BLE connect error", "Press A to retry");
    probeRunning = false;
    return;
  }

  showStatus("GR III control probe", "Checking controls", "Read only; no writes");
  RicohGr3ControlProbeResult result;
  if (!camera.probeGr3ControlSurface(result)) {
    Serial.printf("GR3CTRL_END,status=probe_failed,error=%s\n", camera.lastError().c_str());
    camera.disconnect();
    showStatus("Control probe failed", "GATT read error", "Press A to retry");
    probeRunning = false;
    return;
  }

  Serial.printf("GR3CTRL_SERVICE,name=camera,present=%u\n",
                result.cameraServicePresent ? 1U : 0U);
  printPropertyResult("camera_power",
                      result.cameraPowerPresent,
                      result.cameraPowerReadable,
                      result.cameraPowerWritable,
                      result.cameraPowerNotifiable,
                      result.cameraPowerValueValid,
                      result.cameraPowerValue);
  printPropertyResult("operation_mode",
                      result.operationModePresent,
                      result.operationModeReadable,
                      result.operationModeWritable,
                      result.operationModeNotifiable,
                      result.operationModeValueValid,
                      result.operationModeValue);
  Serial.printf("GR3CTRL_SERVICE,name=shooting,present=%u\n",
                result.shootingServicePresent ? 1U : 0U);
  Serial.printf("GR3CTRL_CHARACTERISTIC,name=operation_request,present=%u,write=%u\n",
                result.operationRequestPresent ? 1U : 0U,
                result.operationRequestWritable ? 1U : 0U);
  Serial.printf("GR3CTRL_CHARACTERISTIC,name=shooting_flavor,present=%u,write=%u\n",
                result.shootingFlavorPresent ? 1U : 0U,
                result.shootingFlavorWritable ? 1U : 0U);

  const bool readCandidatesConfirmed =
      result.cameraPowerValueValid && result.operationModeValueValid;
  const bool shutterCandidateConfirmed =
      result.shootingServicePresent && result.operationRequestWritable;
  Serial.printf("GR3CTRL_END,status=ok,state_reads_confirmed=%u,shutter_surface_confirmed=%u,error=none\n",
                readCandidatesConfirmed ? 1U : 0U,
                shutterCandidateConfirmed ? 1U : 0U);
  camera.disconnect();
  showStatus("Control probe complete",
             readCandidatesConfirmed ? "State reads found" : "State reads incomplete",
             shutterCandidateConfirmed ? "Shutter surface found" : "No shutter candidate");
  probeRunning = false;
}

}  // namespace

void setup() {
  const auto config = M5.config();
  M5.begin(config);
  M5.Display.setRotation(1);

  Serial.begin(115200);
  const uint32_t serialWaitStart = millis();
  while (!Serial && (millis() - serialWaitStart) < kSerialWaitMs) {
    delay(20);
  }
  delay(500);

  camera.begin();
  camera.setServiceCallback(servicePairingInput);
  Serial.println("GR III Ver.2.00 read-only control-surface diagnostic");
  Serial.println("Existing BLE bonds are preserved.");
  runProbe();
}

void loop() {
  M5.update();
  if (M5.BtnA.wasClicked()) {
    runProbe();
  }
  delay(20);
}
