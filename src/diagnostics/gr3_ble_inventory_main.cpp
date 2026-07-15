#include <Arduino.h>
#include <M5Unified.h>

#include "config.h"
#include "ricoh_ble_client.h"

namespace {

RicohBleClient camera;
bool attemptRunning = false;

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

void runInventory() {
  if (attemptRunning) {
    return;
  }
  attemptRunning = true;

  Serial.println();
  Serial.println("GR3INV_BEGIN,schema=1,target=RICOH_GR_III,firmware=2.00");
  Serial.println("SAFETY,no_characteristic_value_reads=1,no_gatt_writes=1");
  Serial.println("NOTICE,pairing_may_create_or_refresh_a_bond_on_camera_and_StickS3");
  showStatus("GR III BLE inventory", "Scanning...", "No GATT writes");

  const RicohBleDeviceInfo device = camera.scanForCamera(String(), String(), 15);
  if (!device.found || !device.connectable) {
    Serial.printf("GR3INV_END,status=scan_failed,error=%s\n", camera.lastError().c_str());
    showStatus("Inventory failed", "Camera not found", "Press A to retry");
    attemptRunning = false;
    return;
  }

  Serial.printf("DEVICE,name=redacted,address=redacted,rssi=%d,address_type=%u,connectable=%u\n",
                device.rssi,
                static_cast<unsigned>(device.addressType),
                device.connectable ? 1U : 0U);
  showStatus("GR III BLE inventory", "Pairing/connecting", "Check camera screen");

  RicohBleConnectOptions options;
  options.timeoutMs = 10000;
  options.securityWaitMs = 15000;
  options.preConnectDelayMs = BLE_SCAN_TO_CONNECT_DELAY_MS;
  options.exchangeMtu = true;
  if (!camera.connect(device, options)) {
    Serial.printf("GR3INV_END,status=connect_failed,error=%s\n", camera.lastError().c_str());
    showStatus("Inventory failed", "Pair/connect error", "Press A to retry");
    attemptRunning = false;
    return;
  }

  showStatus("GR III BLE inventory", "Discovering GATT", "Metadata only");
  RicohGattInventorySummary summary;
  const bool inventoryOk = camera.dumpGattInventory(Serial, summary);
  Serial.printf("GR3INV_END,status=%s,services=%u,characteristics=%u,descriptors=%u,error=%s\n",
                inventoryOk ? "ok" : "inventory_failed",
                static_cast<unsigned>(summary.serviceCount),
                static_cast<unsigned>(summary.characteristicCount),
                static_cast<unsigned>(summary.descriptorCount),
                inventoryOk ? "none" : camera.lastError().c_str());

  camera.disconnect();
  showStatus(inventoryOk ? "Inventory complete" : "Inventory failed",
             inventoryOk ? "Copy serial log" : "See serial error",
             "Press A to run again");
  attemptRunning = false;
}

}  // namespace

void setup() {
  const auto config = M5.config();
  M5.begin(config);
  M5.Display.setRotation(1);

  Serial.begin(115200);
  const uint32_t serialWaitStart = millis();
  while (!Serial && (millis() - serialWaitStart) < 10000) {
    delay(20);
  }
  delay(500);

  Serial.println("GR III Ver.2.00 read-only BLE inventory diagnostic");
  Serial.println("Before retry: enable camera Bluetooth/pairing and close the phone app.");
  camera.begin();
  runInventory();
}

void loop() {
  M5.update();
  if (M5.BtnA.wasClicked()) {
    runInventory();
  }
  delay(20);
}
