#include <Arduino.h>
#include <M5Unified.h>
#include <WiFi.h>
#include <esp_heap_caps.h>

#include "config.h"
#include "gr_api.h"
#include "gr_wifi.h"
#include "mjpeg_stream.h"
#include "ricoh_ble_client.h"

namespace {

constexpr uint32_t kSerialWaitMs = 10000;
constexpr uint32_t kWifiStartSettleMs = 2500;
constexpr uint32_t kProbeDurationMs = 20000;
constexpr uint32_t kTargetFrames = 3;

struct ProbeStats {
  uint32_t frames = 0;
  size_t firstFrameBytes = 0;
  size_t largestFrameBytes = 0;
};

RicohBleClient camera;
GrWifi cameraWifi;
GrApi cameraApi;
MjpegStream mjpeg;
ProbeStats stats;
bool probeRunning = false;
String pairingDigits;
bool pairingPromptShown = false;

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

void eraseSensitiveString(String& value) {
  for (size_t i = 0; i < value.length(); ++i) {
    value.setCharAt(i, '\0');
  }
  value = String();
}

void eraseProfile(RicohGr3WifiProfile& profile) {
  eraseSensitiveString(profile.passphrase);
  eraseSensitiveString(profile.ssid);
  profile = RicohGr3WifiProfile{};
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
        eraseSensitiveString(pairingDigits);
        const bool accepted = camera.submitPairingPasskey(passkey);
        Serial.printf("PAIRING_CODE_SUBMITTED,status=%s,error=%s\n",
                      accepted ? "ok" : "failed",
                      accepted ? "none" : camera.lastError().c_str());
      } else if (pairingDigits.length() > 0) {
        eraseSensitiveString(pairingDigits);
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
      eraseSensitiveString(pairingDigits);
      Serial.println("PAIRING_CODE_INVALID,expected=6_decimal_digits");
    }
  }
  return false;
}

void captureFrame(const uint8_t*, size_t length, void* user) {
  auto* probeStats = static_cast<ProbeStats*>(user);
  if (probeStats == nullptr) {
    return;
  }
  ++probeStats->frames;
  if (probeStats->firstFrameBytes == 0) {
    probeStats->firstFrameBytes = length;
  }
  if (length > probeStats->largestFrameBytes) {
    probeStats->largestFrameBytes = length;
  }
  Serial.printf("FRAME,index=%lu,bytes=%u\n",
                static_cast<unsigned long>(probeStats->frames),
                static_cast<unsigned>(length));
}

bool restoreNetworkType(bool enabledByProbe) {
  if (!enabledByProbe) {
    return true;
  }
  if (!camera.isConnected()) {
    Serial.println("CLEANUP,network_type=not_restored,reason=ble_disconnected");
    return false;
  }
  const bool restored = camera.setGr3NetworkType(RICOH_BLE_GR3_NETWORK_OFF_VALUE);
  Serial.printf("CLEANUP,network_type=%s,error=%s\n",
                restored ? "restored_off" : "restore_failed",
                restored ? "none" : camera.lastError().c_str());
  return restored;
}

void finishFailure(const char* status,
                   const String& error,
                   bool enabledByProbe,
                   RicohGr3WifiProfile& profile) {
  cameraApi.closeLiveView();
  cameraWifi.disconnect();
  eraseProfile(profile);
  const bool restored = restoreNetworkType(enabledByProbe);
  camera.disconnect();
  Serial.printf("GR3AUTO_END,status=%s,network_restored=%u,error=%s\n",
                status,
                restored ? 1U : 0U,
                error.c_str());
  showStatus("GR III probe failed", status, "Press A to retry");
  probeRunning = false;
}

void runProbe() {
  if (probeRunning) {
    return;
  }
  probeRunning = true;
  stats = ProbeStats{};
  RicohGr3WifiProfile profile;
  bool enabledByProbe = false;

  Serial.println();
  Serial.println("GR3AUTO_BEGIN,schema=1,target=RICOH_GR_III,firmware=2.00");
  Serial.println("SAFETY,uuid_discovery=1,credentials_logged=0,credentials_compiled=0,wifi_persistence=0,network_write_values=0_or_1");
  showStatus("GR III auto probe", "Scanning BLE...", "Controlled Wi-Fi write");

  const RicohBleDeviceInfo device = camera.scanForCamera(String(), String(), 15);
  if (!device.found || !device.connectable) {
    finishFailure("ble_scan_failed", camera.lastError(), enabledByProbe, profile);
    return;
  }

  RicohBleConnectOptions options;
  options.timeoutMs = 10000;
  // Allow enough time for the camera code to be relayed over the USB console.
  options.securityWaitMs = 60000;
  options.preConnectDelayMs = BLE_SCAN_TO_CONNECT_DELAY_MS;
  options.exchangeMtu = true;
  options.requireAuthentication = true;
  options.requireBond = true;
  showStatus("GR III auto probe", "Connecting BLE...", "Check camera screen");
  if (!camera.connect(device, options)) {
    finishFailure("ble_connect_failed", camera.lastError(), enabledByProbe, profile);
    return;
  }

  showStatus("GR III auto probe", "Reading Wi-Fi data", "Values stay in RAM");
  if (!camera.readGr3WifiProfile(profile) || !profile.valid) {
    finishFailure("wifi_profile_read_failed", camera.lastError(), enabledByProbe, profile);
    return;
  }
  Serial.printf("PROFILE,network_type=%u,ssid_length=%u,passphrase_length=%u,channel=%u\n",
                static_cast<unsigned>(profile.networkType),
                static_cast<unsigned>(profile.ssid.length()),
                static_cast<unsigned>(profile.passphrase.length()),
                static_cast<unsigned>(profile.channel));

  if (profile.networkType == RICOH_BLE_GR3_NETWORK_OFF_VALUE) {
    showStatus("GR III auto probe", "Enabling camera Wi-Fi", "Network Type: AP");
    if (!camera.setGr3NetworkType(RICOH_BLE_GR3_NETWORK_AP_VALUE)) {
      finishFailure("network_type_write_failed", camera.lastError(), enabledByProbe, profile);
      return;
    }
    enabledByProbe = true;
    Serial.println("NETWORK_WRITE,from=0,to=1,status=ok");
    delay(kWifiStartSettleMs);
  } else if (profile.networkType == RICOH_BLE_GR3_NETWORK_AP_VALUE) {
    Serial.println("NETWORK_WRITE,skipped=already_ap");
  } else {
    const String error = String("unexpected network type ") + profile.networkType;
    finishFailure("network_type_unsupported", error, enabledByProbe, profile);
    return;
  }

  WiFi.persistent(false);
  cameraWifi.begin();
  showStatus("GR III auto probe", "Joining camera Wi-Fi", "Credentials in RAM only");
  const bool wifiOk = cameraWifi.connect(profile.ssid.c_str(),
                                         profile.passphrase.c_str(),
                                         nullptr,
                                         profile.channel,
                                         WIFI_CONNECT_TIMEOUT_MS);
  eraseSensitiveString(profile.passphrase);
  eraseSensitiveString(profile.ssid);
  if (!wifiOk) {
    finishFailure("wifi_connect_failed", cameraWifi.statusText(), enabledByProbe, profile);
    return;
  }

  const String localIp = WiFi.localIP().toString();
  const String gateway = WiFi.gatewayIP().toString();
  const String endpoint = gateway != "0.0.0.0" ? gateway : String(GR_HOST);
  Serial.printf("NETWORK,local_ip=%s,gateway=%s,rssi=%ld,endpoint_source=%s\n",
                localIp.c_str(),
                gateway.c_str(),
                static_cast<long>(WiFi.RSSI()),
                gateway != "0.0.0.0" ? "dhcp_gateway" : "fallback_default");

  cameraApi.setEndpoint(endpoint.c_str(), GR_PORT);
  CameraProps props;
  const bool propsOk = cameraApi.fetchProps(props, PROPS_TIMEOUT_MS);
  Serial.printf("PROPS,status=%s,model=%s,battery_present=%u,error=%s\n",
                propsOk ? "ok" : "failed",
                propsOk && props.model.length() > 0 ? props.model.c_str() : "unknown",
                props.battery.length() > 0 ? 1U : 0U,
                propsOk ? "none" : cameraApi.lastError().c_str());

  showStatus("GR III auto probe", "Opening live view", endpoint.c_str());
  if (!cameraApi.openLiveView()) {
    finishFailure("liveview_http_failed", cameraApi.lastError(), enabledByProbe, profile);
    return;
  }

  uint8_t* frameBuffer = static_cast<uint8_t*>(
      heap_caps_malloc(FRAME_BUFFER_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (frameBuffer == nullptr) {
    frameBuffer = static_cast<uint8_t*>(heap_caps_malloc(FRAME_BUFFER_SIZE, MALLOC_CAP_8BIT));
  }
  if (frameBuffer == nullptr || !mjpeg.begin(frameBuffer, FRAME_BUFFER_SIZE, captureFrame, &stats)) {
    if (frameBuffer != nullptr) {
      heap_caps_free(frameBuffer);
    }
    finishFailure("frame_buffer_failed", "MJPEG frame buffer unavailable", enabledByProbe, profile);
    return;
  }

  showStatus("GR III auto probe", "Reading live view", "Waiting for 3 frames");
  uint8_t readBuffer[STREAM_READ_BUFFER_SIZE];
  const uint32_t startedAt = millis();
  uint32_t receivedBytes = 0;
  while ((millis() - startedAt) < kProbeDurationMs &&
         stats.frames < kTargetFrames &&
         cameraApi.isLiveViewOpen()) {
    const int bytesRead = cameraApi.readLiveView(readBuffer, sizeof(readBuffer));
    if (bytesRead > 0) {
      receivedBytes += static_cast<uint32_t>(bytesRead);
      mjpeg.process(readBuffer, static_cast<size_t>(bytesRead));
    } else {
      delay(2);
    }
    yield();
  }

  const bool framesOk = stats.frames > 0;
  const String streamError = cameraApi.lastError();
  cameraApi.closeLiveView();
  cameraWifi.disconnect();
  heap_caps_free(frameBuffer);
  eraseProfile(profile);
  const bool restored = restoreNetworkType(enabledByProbe);
  camera.disconnect();

  Serial.printf(
      "GR3AUTO_END,status=%s,props_ok=%u,liveview_http_ok=1,received_bytes=%lu,frames=%lu,first_frame_bytes=%u,largest_frame_bytes=%u,dropped=%lu,network_restored=%u,error=%s\n",
      framesOk ? "ok" : "no_complete_frames",
      propsOk ? 1U : 0U,
      static_cast<unsigned long>(receivedBytes),
      static_cast<unsigned long>(stats.frames),
      static_cast<unsigned>(stats.firstFrameBytes),
      static_cast<unsigned>(stats.largestFrameBytes),
      static_cast<unsigned long>(mjpeg.droppedFrames()),
      restored ? 1U : 0U,
      streamError.length() > 0 ? streamError.c_str() : "none");
  showStatus(framesOk ? "GR III probe complete" : "GR III probe partial",
             framesOk ? "Live view frames OK" : "No complete frames",
             restored ? "Camera Wi-Fi restored" : "Turn camera Wi-Fi off");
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
  const bool bondsCleared = camera.deleteAllBonds();
  Serial.printf("LOCAL_BONDS_CLEARED,status=%s\n", bondsCleared ? "ok" : "failed");
  runProbe();
}

void loop() {
  M5.update();
  if (M5.BtnA.wasClicked()) {
    runProbe();
  }
  delay(20);
}
