#pragma once

#include <stdint.h>

enum class RicohCameraGeneration : uint8_t {
  Gr3,
  Gr4,
};

enum class RicohPairingIo : uint8_t {
  DisplayConfirm,
  KeyboardInput,
};

struct RicohProtocolCapabilities {
  constexpr RicohProtocolCapabilities(bool wlanByUuidValue = false,
                                      bool powerStateValue = false,
                                      bool operationModeValue = false,
                                      bool powerStateNotifyValue = false,
                                      bool shutterValue = false,
                                      bool shutterUsesFlavorValue = false)
      : wlanByUuid(wlanByUuidValue),
        powerState(powerStateValue),
        operationMode(operationModeValue),
        powerStateNotify(powerStateNotifyValue),
        shutter(shutterValue),
        shutterUsesFlavor(shutterUsesFlavorValue) {}

  bool wlanByUuid;
  bool powerState;
  bool operationMode;
  bool powerStateNotify;
  bool shutter;
  bool shutterUsesFlavor;
};

struct RicohProtocolProfile {
  constexpr RicohProtocolProfile(
      RicohCameraGeneration generationValue = RicohCameraGeneration::Gr4,
      const char* idValue = "gr4",
      const char* displayNameValue = "RICOH GR IV",
      RicohPairingIo pairingIoValue = RicohPairingIo::DisplayConfirm,
      bool requireAuthenticationValue = false,
      bool requireBondValue = false,
      uint32_t firstPairingSecurityWaitMsValue = 7000,
      uint32_t bondedSecurityWaitMsValue = 1500,
      RicohProtocolCapabilities capabilitiesValue = RicohProtocolCapabilities())
      : generation(generationValue),
        id(idValue),
        displayName(displayNameValue),
        pairingIo(pairingIoValue),
        requireAuthentication(requireAuthenticationValue),
        requireBond(requireBondValue),
        firstPairingSecurityWaitMs(firstPairingSecurityWaitMsValue),
        bondedSecurityWaitMs(bondedSecurityWaitMsValue),
        capabilities(capabilitiesValue) {}

  RicohCameraGeneration generation;
  const char* id;
  const char* displayName;
  RicohPairingIo pairingIo;
  bool requireAuthentication;
  bool requireBond;
  uint32_t firstPairingSecurityWaitMs;
  uint32_t bondedSecurityWaitMs;
  RicohProtocolCapabilities capabilities;
};

inline const RicohProtocolProfile& ricohGr3ProtocolProfile() {
  static const RicohProtocolProfile profile = {
      RicohCameraGeneration::Gr3,
      "gr3",
      "RICOH GR III",
      RicohPairingIo::KeyboardInput,
      true,
      true,
      60000,
      7000,
      RicohProtocolCapabilities(true, false, false, false, true, false),
  };
  return profile;
}

inline const RicohProtocolProfile& ricohGr4ProtocolProfile() {
  static const RicohProtocolProfile profile = {
      RicohCameraGeneration::Gr4,
      "gr4",
      "RICOH GR IV",
      RicohPairingIo::DisplayConfirm,
      false,
      false,
      7000,
      1500,
      RicohProtocolCapabilities(false, true, true, true, true, true),
  };
  return profile;
}

inline RicohCameraGeneration defaultRicohCameraGeneration() {
#if defined(RICOH_CAMERA_PROFILE_GR3) || defined(RICOH_CAMERA_PROFILE_DEFAULT_GR3)
  return RicohCameraGeneration::Gr3;
#else
  return RicohCameraGeneration::Gr4;
#endif
}

inline RicohCameraGeneration& selectedRicohCameraGeneration() {
  static RicohCameraGeneration generation = defaultRicohCameraGeneration();
  return generation;
}

inline void selectRicohProtocolProfile(RicohCameraGeneration generation) {
  selectedRicohCameraGeneration() = generation;
}

inline const RicohProtocolProfile& activeRicohProtocolProfile() {
  return selectedRicohCameraGeneration() == RicohCameraGeneration::Gr3
             ? ricohGr3ProtocolProfile()
             : ricohGr4ProtocolProfile();
}
