#include "ble_reconnect_policy.h"

#include <cctype>
#include <cstring>

bool hasDirectBleReconnectIdentity(const char* bleAddress, bool bleAddressTypeKnown) {
  return bleAddressTypeKnown && bleAddress != nullptr && std::strlen(bleAddress) > 0;
}

bool bleCandidateMatchesStoredIdentity(const char* storedBleAddress,
                                       const char* candidateBleAddress) {
  if (storedBleAddress == nullptr || storedBleAddress[0] == '\0') {
    return true;
  }
  if (candidateBleAddress == nullptr || candidateBleAddress[0] == '\0') {
    return false;
  }

  size_t index = 0;
  while (storedBleAddress[index] != '\0' && candidateBleAddress[index] != '\0') {
    const unsigned char stored = static_cast<unsigned char>(storedBleAddress[index]);
    const unsigned char candidate = static_cast<unsigned char>(candidateBleAddress[index]);
    if (std::tolower(stored) != std::tolower(candidate)) {
      return false;
    }
    ++index;
  }
  return storedBleAddress[index] == '\0' && candidateBleAddress[index] == '\0';
}

bool shouldTreatBleSecurityFailureAsStandby(bool manualWakeOverride,
                                            const char* errorText) {
  if (manualWakeOverride || errorText == nullptr) {
    return false;
  }

  const char* cursor = errorText;
  while (*cursor != '\0') {
    const char expected[] = "security";
    size_t match = 0;
    while (cursor[match] != '\0' && expected[match] != '\0' &&
           std::tolower(static_cast<unsigned char>(cursor[match])) == expected[match]) {
      ++match;
    }
    if (expected[match] == '\0') {
      return true;
    }
    ++cursor;
  }
  return false;
}
