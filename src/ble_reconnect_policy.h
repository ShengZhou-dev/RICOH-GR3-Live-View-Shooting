#pragma once

bool hasDirectBleReconnectIdentity(const char* bleAddress, bool bleAddressTypeKnown);

// With no stored identity discovery remains open. Once a camera is stored,
// reconnect must stay pinned to that address until the user clears pairing.
bool bleCandidateMatchesStoredIdentity(const char* storedBleAddress,
                                       const char* candidateBleAddress);

// A security disconnect while probing a sleeping stored camera normally
// enters the standby backoff. During an explicit Button A wake, the camera may
// briefly drop that first security handshake while its BLE stack is starting;
// the same wake attempt must be allowed to retry instead of restoring Guard.
bool shouldTreatBleSecurityFailureAsStandby(bool manualWakeOverride,
                                            const char* errorText);
