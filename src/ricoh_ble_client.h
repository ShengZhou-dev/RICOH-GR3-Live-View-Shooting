#pragma once

#include <Arduino.h>

#include "ricoh_protocol_profile.h"

struct RicohBleDeviceInfo {
  bool found = false;
  String name;
  String address;
  uint8_t addressType = 0;
  int rssi = 0;
  bool connectable = false;
  bool hasInfoService = false;
  bool hasCameraService = false;
  bool hasShootingService = false;
  bool hasControlService = false;
};

struct RicohBleWifiCredentials {
  bool valid = false;
  bool encryptedPassphrase = false;
  int securityType = -1;
  uint16_t frequencyMhz = 0;
  uint8_t channel = 0;
  String ssid;
  String passphrase;
  String bssid;
};

struct RicohBleConnectOptions {
  uint32_t timeoutMs = 0;
  uint32_t securityWaitMs = 0;
  uint32_t preConnectDelayMs = 0;
  bool exchangeMtu = true;
  bool requireAuthentication = false;
  bool requireBond = false;
  bool prepareShutter = true;
};

enum class RicohCameraPowerState {
  Unknown,
  On,
  OffOrShuttingDown,
};

enum class RicohCameraOperationMode {
  Unknown,
  Capture,
  Playback,
  BleStartup,
  Other,
  PowerOffTransfer,
};

#ifdef RICOH_ENABLE_GATT_INVENTORY
struct RicohGattInventorySummary {
  uint16_t serviceCount = 0;
  uint16_t characteristicCount = 0;
  uint16_t descriptorCount = 0;
};
#endif

#ifdef RICOH_ENABLE_GR3_CONTROL_PROBE
struct RicohGr3ControlProbeResult {
  bool cameraServicePresent = false;
  bool cameraPowerPresent = false;
  bool cameraPowerReadable = false;
  bool cameraPowerWritable = false;
  bool cameraPowerNotifiable = false;
  bool cameraPowerValueValid = false;
  uint8_t cameraPowerValue = 0xFF;
  bool operationModePresent = false;
  bool operationModeReadable = false;
  bool operationModeWritable = false;
  bool operationModeNotifiable = false;
  bool operationModeValueValid = false;
  uint8_t operationModeValue = 0xFF;
  bool shootingServicePresent = false;
  bool operationRequestPresent = false;
  bool operationRequestWritable = false;
  bool shootingFlavorPresent = false;
  bool shootingFlavorWritable = false;
};
#endif

#if defined(RICOH_ENABLE_GR3_WIFI_PROBE) || defined(RICOH_CAMERA_PROFILE_GR3) || defined(RICOH_CAMERA_PROFILE_RUNTIME)
struct RicohGr3WifiProfile {
  bool valid = false;
  uint8_t networkType = 0xFF;
  uint8_t channel = 0;
  String ssid;
  String passphrase;
};
#endif

class RicohBleClient {
public:
  using ServiceCallback = bool (*)();

  void begin();
  const RicohProtocolProfile& protocolProfile() const;
  bool setPairingPasskey(uint32_t passkey);
#ifdef RICOH_ENABLE_INTERACTIVE_PAIRING
  bool pairingPasskeyRequested() const;
  bool submitPairingPasskey(uint32_t passkey);
#endif
  void setServiceCallback(ServiceCallback callback);
  RicohBleDeviceInfo scanForCamera(const String& preferredAddress, const String& preferredName, uint32_t scanSeconds);
  bool connect(const RicohBleDeviceInfo& info, uint32_t timeoutMs);
  bool connect(const RicohBleDeviceInfo& info, const RicohBleConnectOptions& options);
  bool isBonded(const RicohBleDeviceInfo& info);
  bool isConnected() const;
#ifdef RICOH_ENABLE_GATT_INVENTORY
  bool dumpGattInventory(Print& output, RicohGattInventorySummary& summary);
#endif
#ifdef RICOH_ENABLE_GR3_CONTROL_PROBE
  bool probeGr3ControlSurface(RicohGr3ControlProbeResult& result);
  bool enableGr3ControlProbeNotifications();
  bool consumeGr3ControlProbeNotifications(int& powerValue, int& operationModeValue);
#endif
#ifdef RICOH_ENABLE_GR3_SHUTTER_PROBE
  bool shootGr3Probe(bool autofocus = true);
#endif
#if defined(RICOH_ENABLE_GR3_WIFI_PROBE) || defined(RICOH_CAMERA_PROFILE_GR3) || defined(RICOH_CAMERA_PROFILE_RUNTIME)
  bool readGr3WifiProfile(RicohGr3WifiProfile& profile);
  bool setGr3NetworkType(uint8_t networkType);
#endif
  bool shutterReady() const;
  bool supportsShutter() const;
  bool prepareShutter();
  bool shoot(bool autofocus = true);
  bool openWifi();
  bool readPowerState(RicohCameraPowerState& state);
  bool readOperationMode(RicohCameraOperationMode& mode);
  bool enterCaptureMode();
  bool enablePowerStateNotify();
  bool consumePowerOffNotification();
  bool waitForWifiCredentials(RicohBleWifiCredentials& credentials, uint32_t timeoutMs);
  void disconnect();
  int consumeDisconnectReason();
  void clearDisconnectReason();
  bool deleteAllBonds();
  void resetStack(bool clearObjects = false);
  bool lastFailureWasResourceExhausted() const;

  String statusText() const;
  const String& lastError() const;

private:
  bool prepareShutterCharacteristics(String& errorOut,
                                     uint32_t* serviceLookupMs = nullptr,
                                     uint32_t* characteristicLookupMs = nullptr);
  void clearCachedShutterCharacteristics();
  bool _begun = false;
  bool _connected = false;
  bool _lastFailureResourceExhausted = false;
  String _lastError;
  void* _client = nullptr;
  void* _operationRequestCharacteristic = nullptr;
  void* _shootingFlavorCharacteristic = nullptr;
};
