#include <Arduino.h>
#include <M5Unified.h>
#include <WiFi.h>
#include <esp_heap_caps.h>

#include "config.h"
#include "gr_api.h"
#include "gr_wifi.h"
#include "mjpeg_stream.h"

namespace {

constexpr uint32_t kSerialWaitMs = 10000;
constexpr uint32_t kProbeDurationMs = 20000;
constexpr uint32_t kTargetFrames = 3;

struct ProbeStats {
  uint32_t frames = 0;
  size_t firstFrameBytes = 0;
  size_t largestFrameBytes = 0;
};

GrWifi cameraWifi;
GrApi cameraApi;
MjpegStream mjpeg;
ProbeStats stats;
bool probeRunning = false;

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

void drainLineEndings() {
  while (Serial.available()) {
    const int next = Serial.peek();
    if (next != '\r' && next != '\n') {
      break;
    }
    Serial.read();
  }
}

String readSerialLine(const char* prompt, bool allowEmpty) {
  drainLineEndings();
  Serial.println(prompt);
  String value;
  while (true) {
    while (Serial.available()) {
      const char c = static_cast<char>(Serial.read());
      if (c == '\r' || c == '\n') {
        if (allowEmpty || value.length() > 0) {
          return value;
        }
        continue;
      }
      if (c == 0x08 || c == 0x7F) {
        if (value.length() > 0) {
          value.remove(value.length() - 1);
        }
        continue;
      }
      if (c >= 0x20 && c <= 0x7E && value.length() < 64) {
        value += c;
      }
    }
    M5.update();
    delay(10);
  }
}

void eraseSensitiveString(String& value) {
  for (size_t i = 0; i < value.length(); ++i) {
    value.setCharAt(i, '\0');
  }
  value = String();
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

void runProbe() {
  if (probeRunning) {
    return;
  }
  probeRunning = true;
  stats = ProbeStats{};

  Serial.println();
  Serial.println("GR3WIFI_BEGIN,schema=1,target=RICOH_GR_III,firmware=2.00");
  Serial.println("SAFETY,no_ble=1,credentials_not_logged=1,credentials_not_compiled=1,wifi_persistence=0");
  Serial.println("Manually enable camera Wi-Fi before entering credentials.");
  showStatus("GR III Wi-Fi probe", "Open serial monitor", "Enter credentials");

  String ssid = readSerialLine("SSID (input is not echoed in logs), then Enter:", false);
  String password = readSerialLine("Password (input is not echoed in logs; empty allowed), then Enter:", true);
  Serial.printf("INPUT,ssid_length=%u,password_length=%u\n",
                static_cast<unsigned>(ssid.length()),
                static_cast<unsigned>(password.length()));

  WiFi.persistent(false);
  cameraWifi.begin();
  showStatus("GR III Wi-Fi probe", "Connecting...", "Credentials in RAM only");
  const bool wifiOk = cameraWifi.connect(ssid.c_str(), password.c_str(), WIFI_CONNECT_TIMEOUT_MS);
  eraseSensitiveString(password);
  if (!wifiOk) {
    Serial.printf("GR3WIFI_END,status=wifi_failed,wifi_status=%s\n",
                  cameraWifi.statusText().c_str());
    showStatus("Wi-Fi probe failed", "Could not connect", "Press A to retry");
    eraseSensitiveString(ssid);
    probeRunning = false;
    return;
  }

  eraseSensitiveString(ssid);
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
                propsOk ? props.model.c_str() : "unknown",
                props.battery.length() > 0 ? 1U : 0U,
                propsOk ? "none" : cameraApi.lastError().c_str());

  showStatus("GR III Wi-Fi probe", "Opening live view", endpoint.c_str());
  const bool liveViewOk = cameraApi.openLiveView();
  if (!liveViewOk) {
    Serial.printf("GR3WIFI_END,status=liveview_http_failed,props_ok=%u,error=%s\n",
                  propsOk ? 1U : 0U,
                  cameraApi.lastError().c_str());
    cameraWifi.disconnect();
    showStatus("Wi-Fi probe failed", "LiveView HTTP error", "Press A to retry");
    probeRunning = false;
    return;
  }

  uint8_t* frameBuffer = static_cast<uint8_t*>(
      heap_caps_malloc(FRAME_BUFFER_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (frameBuffer == nullptr) {
    frameBuffer = static_cast<uint8_t*>(heap_caps_malloc(FRAME_BUFFER_SIZE, MALLOC_CAP_8BIT));
  }
  if (frameBuffer == nullptr || !mjpeg.begin(frameBuffer, FRAME_BUFFER_SIZE, captureFrame, &stats)) {
    Serial.println("GR3WIFI_END,status=frame_buffer_failed");
    if (frameBuffer != nullptr) {
      heap_caps_free(frameBuffer);
    }
    cameraApi.closeLiveView();
    cameraWifi.disconnect();
    showStatus("Wi-Fi probe failed", "Frame buffer error", "Press A to retry");
    probeRunning = false;
    return;
  }

  showStatus("GR III Wi-Fi probe", "Reading stream...", "Waiting for 3 frames");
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

  Serial.printf(
      "GR3WIFI_END,status=%s,props_ok=%u,liveview_http_ok=1,received_bytes=%lu,frames=%lu,first_frame_bytes=%u,largest_frame_bytes=%u,dropped=%lu,error=%s\n",
      framesOk ? "ok" : "no_complete_frames",
      propsOk ? 1U : 0U,
      static_cast<unsigned long>(receivedBytes),
      static_cast<unsigned long>(stats.frames),
      static_cast<unsigned>(stats.firstFrameBytes),
      static_cast<unsigned>(stats.largestFrameBytes),
      static_cast<unsigned long>(mjpeg.droppedFrames()),
      streamError.length() > 0 ? streamError.c_str() : "none");
  showStatus(framesOk ? "Wi-Fi probe complete" : "Wi-Fi probe partial",
             framesOk ? "LiveView frames OK" : "No complete frames",
             "Copy log; A to retry");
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
  runProbe();
}

void loop() {
  M5.update();
  if (M5.BtnA.wasClicked()) {
    runProbe();
  }
  delay(20);
}

