# GR III Ver.2.00 protocol evidence

This file separates upstream GR IV implementation details from GR III hardware
evidence. No GR IV UUID, handle, payload, or state value may be copied into a
GR III execution path merely because it exists upstream.

## Evidence levels

| Level | Meaning | Allowed use |
|---|---|---|
| E0 | discussion or unsupported claim | planning only |
| E1 | traceable source/document, not verified on this camera | diagnostic candidate only |
| E2 | read-only inventory/read on GR III Ver.2.00 | controlled read path |
| E3 | controlled operation reproduced on this camera | opt-in experimental profile |
| E4 | repeated regression across restarts/devices | default profile candidate |

## Target

| Field | Value |
|---|---|
| Camera | Ricoh GR III |
| Camera firmware | Ver.2.00 |
| StickS3 environments | `gr3-ble-inventory` / `gr3-wifi-probe` / `gr3-ble-wifi-probe` / `gr3-sticks3` |
| Upstream reference | `sky18Dragon/RICOH-GR-Live-View-Shooting` |
| Upstream baseline | `b74c29cc0830c7d76fed4fe81da113219e1cf0c8` |

## Capability matrix

Only identifiers captured from the target camera are promoted to E2. Secret
values are never recorded in this file.

| Capability | GR III status | Verified identity/value | Next evidence |
|---|---|---|---|
| BLE advertising identity | E2 | GR-style local name; full name/address redacted | repeat after camera restart |
| Pairing/encryption | E3 | passkey entry; encrypted, authenticated, bonded connection; reconnect reused the bond | repeat across cold boots |
| GATT service inventory | E2 | 9 services, 62 characteristics, 91 descriptors | repeat after camera restart |
| Wi-Fi AP control | E3 | UUID-discovered Network Type accepted `0 -> 1 -> 0` | repeat after camera restart |
| SSID/passphrase access | E3 | authenticated reads succeeded; only lengths were logged | repeat after bonded reconnect; never commit values |
| Power/operation state | E2 / partial | Camera Power UUID and Operation Mode UUID are readable; on/capture samples returned `1`/`0` | correlate sleep/off/playback values and notifications |
| HTTP props | E3 | `/v1/props` returned model `RICOH GR III` and battery data | repeat after camera restart |
| HTTP live-view | E3 | `/v1/liveview` supplied complete JPEG frames to the formal display pipeline | repeat across cameras and longer runs |
| StickS3 display rendering | E3 | user visually confirmed GR III live image; logs confirmed decoded/pushed frames | repeat across power cycles and another camera |
| Cached reconnect/recovery | E3 | authenticated BLE and cached Wi-Fi recovered LiveView after link/stream interruptions | repeat across cold boots |
| AF/shutter | E3 | guarded Operation Request write caused AF capture and saved one image | repeat from integrated LiveView and across restarts |

## Published control candidates awaiting target-camera verification

The independent `ricoh-gr-bluetooth-api` reference lists GR III among its
supported models and documents the following candidates. They are E1 inputs to
the read-only `gr3-control-probe`, not enabled application behavior:

| Role | Candidate UUID | Published behavior | Local status |
|---|---|---|---|
| Camera Power | `b58ce84c-0666-4de9-bec8-2d27b27b3211` | read/write/notify; `0` off, `1` on, `2` sleep | E1; awaiting safe read |
| Operation Mode | `1452335a-ec7f-4877-b8ab-0f72e18bb295` | read/write/notify; values `0`–`4` | E1 for GR III semantics; awaiting safe read |
| Operation Request | `559644b8-e0bc-4011-929b-5cf9199851e7` | write `{operation, parameter}` under Shooting service | E1; metadata check only, no write |

Sources:

- <https://github.com/dm-zharov/ricoh-gr-bluetooth-api/blob/main/camera/camera_power.md>
- <https://github.com/dm-zharov/ricoh-gr-bluetooth-api/blob/main/camera/operation_mode.md>
- <https://github.com/dm-zharov/ricoh-gr-bluetooth-api/blob/main/shooting/operation_request.md>

## Verified GR III WLAN GATT surface

Captured from the target GR III Ver.2.00 on 2026-07-15. Handles are evidence
for this firmware instance only; the implementation must discover by UUID.

| Role | UUID | Handle | Properties | Evidence |
|---|---|---:|---|---|
| WLAN service | `f37f568f-9071-445d-a938-5441f2e82399` | `0x00EE`–`0x00F7` | — | E2 |
| Network type | `9111cdd0-9f01-45c4-a2d4-e09e8fb0424d` | `0x00F0` | read, write, notify | E2 identity/property |
| SSID | `90638e5a-e77d-409d-b550-78f7e1ca5ab4` | `0x00F3` | read, write | E2 identity/property |
| Passphrase | `0f38279c-fe9e-461b-8596-81287e8c9a81` | `0x00F5` | read, write | E2 identity/property |
| Channel | `51de6ebc-0f22-4357-87e4-b1fa1d385ab8` | `0x00F7` | read, write | E2 identity/property |

The independently published reverse-engineering reference identifies the same
UUIDs and documents Network Type as one signed byte (`0 = off`, `1 = AP`) and
SSID/passphrase as UTF-8 strings. The target-camera experiment below promotes
the exercised semantics to E3:

- <https://github.com/dm-zharov/ricoh-gr-bluetooth-api/tree/main/wlan_control_command>

## Experiment GR3-E2-001

| Field | Value |
|---|---|
| Date | 2026-07-15 |
| Camera | Ricoh GR III, firmware Ver.2.00 |
| Diagnostic | `gr3-ble-inventory` |
| Initial state | Camera on, Bluetooth enabled; Image Sync closed |
| Result | scan, encrypted connection and metadata-only GATT inventory succeeded |
| Connection | encrypted: yes; authenticated: no; initial connection reported bonded: no; MTU: 255 |
| Inventory | 9 services; 62 characteristics; 91 descriptors |
| Camera UI | user confirmed pairing succeeded |
| Writes/value reads | none |
| End marker | `GR3INV_END,status=ok,...,error=none` |
| Evidence level | E2 |

## Experiment GR3-E3-002

| Field | Value |
|---|---|
| Date | 2026-07-15 |
| Camera | Ricoh GR III, firmware Ver.2.00 |
| Diagnostic | `gr3-ble-wifi-probe` |
| Initial state | Camera on; Bluetooth pairing mode; Network Type read as `0` |
| Pairing method | StickS3 advertised keyboard-only I/O; camera displayed a six-digit passkey; passkey entered over USB serial |
| Security result | encrypted: yes; authenticated: yes; bonded: yes |
| Credential read | succeeded; SSID length 9, passphrase length 8, channel 6; values not logged or persisted |
| Controlled write | Network Type `0 -> 1`, then restored `1 -> 0` during cleanup |
| Wi-Fi result | connected in 500 ms; DHCP gateway `192.168.0.1`; RSSI -43 dBm |
| HTTP props | succeeded; model reported as `RICOH GR III`; battery field present |
| HTTP live-view | succeeded; 3 complete JPEG frames; 111,584 bytes received; 0 dropped frames |
| JPEG frame sizes | 36,734 / 36,227 / 38,422 bytes |
| End marker | `GR3AUTO_END,status=ok,...,network_restored=1,error=none` |
| Evidence level | E3 |

The earlier display/confirm I/O declaration negotiated an encrypted but
unauthenticated Just Works bond (`authenticated=0`). Reads of the protected
WLAN characteristics then failed with ATT insufficient authentication. The
GR III pairing profile must therefore use keyboard-input capability and must
require all three states: encrypted, authenticated, and bonded.

## Experiment GR3-E3-003

| Field | Value |
|---|---|
| Date | 2026-07-15 |
| Camera | Ricoh GR III, firmware Ver.2.00 |
| Firmware environment | `gr3-sticks3` |
| Profile | `gr3`; keyboard passkey input; authentication and bond required |
| Initial reconnect | existing authenticated bond reused without a new passkey |
| Wi-Fi | UUID WLAN activation; fresh values then isolated GR III NVS cache |
| HTTP | `/v1/props` identified `RICOH GR III`; `/v1/liveview` opened successfully |
| Display | JPEG frames decoded and pushed to the StickS3 canvas; user visually confirmed live camera image |
| Observed rate | approximately 4.2–5.0 FPS |
| Observation window | approximately 20 minutes |
| Frame evidence | more than 4,500 cumulative MJPEG frames observed; dropped-frame counter remained 0 |
| Recovery | LiveView/BLE interruptions were detected; BLE, Wi-Fi, HTTP and display recovered automatically |
| Safety boundary | GR III shutter, power-state reads, operation-mode reads and power notifications disabled |
| Evidence level | E3; one camera only, therefore not E4 |

`0x213`/decimal `531` was observed during a GR III link interruption. Its
GR IV power-off meaning is not promoted to GR III. The GR III profile treats
it as generic link loss and immediately enters normal recovery.

## Experiment GR3-E3-004

| Field | Value |
|---|---|
| Date | 2026-07-15 |
| Camera | Ricoh GR III, firmware Ver.2.00 |
| Firmware environment | `universal-sticks3` |
| Startup selector | GR III and GR IV cards displayed; short Button A switched the highlight and long Button A confirmed |
| Idle behavior | selector did not auto-enter a profile; two-minute no-input power-off and countdown were user-confirmed |
| Persistence | selected generation was saved and shown as the next boot's highlighted choice |
| Profile isolation | selected GR III loaded the existing `ricoh_gr3` identity/Wi-Fi cache rather than the GR IV `ricoh2` namespace |
| Dynamic UI | connection/status title and live-view model label displayed GR III instead of the former hard-coded GR IV title |
| Reconnect | authenticated BLE bond, cached Wi-Fi, `/v1/props` and `/v1/liveview` recovered after selection |
| Preview | user visually confirmed live camera image; observed serial stats remained near 4.6–4.8 FPS with 0 dropped frames |
| Scope | universal firmware's GR III branch tested on one camera; GR IV selection branch not re-tested in this experiment |
| Evidence level | E3; one camera only, therefore not E4 |

## Experiment GR3-E2-005

| Field | Value |
|---|---|
| Date | 2026-07-16 |
| Camera | Ricoh GR III, firmware Ver.2.00 |
| Diagnostic | `gr3-control-probe` |
| Safety boundary | read Camera Power and Operation Mode only; no GATT writes; no shutter request |
| Security | existing authenticated bond reused; encrypted, authenticated and bonded |
| Camera Power | candidate UUID present with read/write/notify; one-byte read returned `1` |
| Operation Mode | candidate UUID present with read/write/notify; one-byte read returned `3` (`Other` candidate; not treated as Capture) |
| Shooting service | present |
| Operation Request | present and writable |
| Shooting Flavor | present and writable; semantics not promoted to GR III |
| End marker | `GR3CTRL_END,status=ok,state_reads_confirmed=1,shutter_surface_confirmed=1,error=none` |
| Evidence level | E2 metadata and safe reads; no control semantics promoted yet |

The first state sample proves the identifiers and readable values but does not
yet correlate all state meanings. In particular, value `3` remains blocked for
shutter and Wi-Fi policy. A controlled shutter diagnostic must require a fresh
Power `1` plus Operation Mode `0` before issuing its single write.

## Experiment GR3-E3-006

| Field | Value |
|---|---|
| Date | 2026-07-16 |
| Camera | Ricoh GR III, firmware Ver.2.00 |
| Diagnostic | `gr3-shutter-probe` |
| Precondition | authenticated bond; fresh Camera Power `1`; fresh Operation Mode `0`; writable Operation Request |
| User gate | continuous two-second StickS3 Button A hold |
| Write | one Operation Request `{Start Shooting, AF}`; no Shooting Flavor pre-write |
| Protocol result | write-with-response completed successfully |
| Physical result | user confirmed one successful capture and saved test image |
| Repeat protection | one attempt permitted per StickS3 boot |
| End marker | `GR3SHUTTER_END,status=write_ok,error=none` |
| Evidence level | E3 on one GR III Ver.2.00 body |

The integrated GR III profile may enable Button A shutter using Operation
Request alone. GR IV retains its separate, previously verified Shooting Flavor
plus Operation Request sequence. This result does not by itself enable GR III
power-state guarding or notification handling.

## Experiment GR3-E3-007

| Field | Value |
|---|---|
| Date | 2026-07-16 |
| Camera | Ricoh GR III, firmware Ver.2.00 |
| Firmware environment | `universal-sticks3` |
| Context | GR III selected; normal application LiveView running |
| Input | normal short Button A press |
| Protocol path | GR III Operation Request `{Start Shooting, AF}` without GR IV Shooting Flavor pre-write |
| Physical result | user confirmed successful capture |
| Perceived latency | approximately 0.5 seconds from Button A press to capture; source not yet separated between firmware scheduling, BLE write, autofocus and shutter actuation |
| Evidence level | E3 integrated application path on one camera body |

Before changing the GR III payload, instrument Button A detection and BLE
write completion. A successful, focus-dependent delay is not by itself
evidence that the GR IV Shooting Flavor pre-write should be copied to GR III.

## Experiment GR3-E3-008

| Field | Value |
|---|---|
| Date | 2026-07-16 |
| Camera | Ricoh GR III, firmware Ver.2.00 |
| Firmware environment | `universal-sticks3` |
| Baseline first shot | button poll upper bound 117 ms; UI 16 ms; service lookup 212 ms; characteristic discovery 3,750 ms; Operation Request write 100 ms; firmware total 4,079 ms |
| Same-connection second shot | button poll upper bound 117 ms; cached lookup 1 ms; Operation Request write 108 ms; firmware total 126 ms |
| Change | discover and cache UUID-selected shutter characteristics immediately after authenticated BLE connection, before Wi-Fi LiveView; dispatch Button A without a pre-shot full-screen status draw |
| Optimized cold-start first shot | button poll upper bound 2 ms in this sample; cached lookup 0 ms; Operation Request write 187 ms; firmware total 187 ms |
| Startup cost | shutter preparation added 3,192 ms to this connection (`service=192 ms`, `characteristic=3,000 ms`) |
| UI result | user confirmed no transient BLE status page and described the first shot as sufficiently fast |
| Physical result | user confirmed successful AF capture before and after optimization |
| Evidence level | E3 integrated latency regression on one GR III Ver.2.00 body |

The cache holds NimBLE objects only for the current authenticated connection
and is cleared on disconnect. It does not persist or hard-code target handles.
GR III still uses Operation Request alone; GR IV retains its verified Shooting
Flavor pre-write.

## Experiment GR3-E3-009

| Field | Value |
|---|---|
| Date | 2026-07-16 |
| Camera | Ricoh GR III, firmware Ver.2.00 |
| Firmware environment | `universal-sticks3` |
| Scope | Power State notify, Operation Mode, standby guard and manual wake |
| Power-off result | LiveView/Wi-Fi/BLE closed; UI remained at `CAMERA SLEEPING` / `PRESS A TO WAKE`; automatic reconnect stayed stopped |
| Manual-wake result | Button A rebuilt BLE, used the GR III wake fast path, confirmed `CAPTURE`, reopened Wi-Fi and restored LiveView |
| User result | repeated power-off, standby and manual-wake checks reported stable and passed |
| Evidence level | E3 integrated power-policy path on one GR III Ver.2.00 body |

GR III disconnect reason `0x213` was not sufficiently specific by itself.
The integrated guard therefore relies on the verified Power `0x00`
notification and standby Operation Mode evidence instead of treating every
GR III `0x213` as camera power-off.

## Experiment GR3-E3-010

| Field | Value |
|---|---|
| Date | 2026-07-16 |
| Camera | Ricoh GR III, firmware Ver.2.00 |
| Firmware environment | `universal-sticks3` |
| Button B request | empty-body `POST /v1/lens/focus` |
| Focus response | HTTP 200 in 71 ms; JSON contained `errCode=200` and a `captureId` |
| Physical focus result | user confirmed autofocus completed without an unintended photograph |
| LiveView behavior | camera closed the old stream; direct background reopen succeeded in 1,106 ms; total focus action 1,177 ms |
| Recovery result | no `PREVIEW_RUNNING -> BLE_READY` transition and no BLE connection screen |
| Button A request | GR III Operation Request `{Start Shooting, NO_AF}` (`param=0`) |
| Button A timing | BLE write 111 ms; total firmware dispatch 112 ms in the captured sample |
| Physical capture result | user confirmed successful photograph without a second autofocus cycle |
| Evidence level | E3 integrated split-focus/shutter path on one GR III Ver.2.00 body |

Button B long-press remains pairing reset. The short action is emitted only on
release and is suppressed after the long-press threshold, so a reset does not
also send a focus request.

## Experiment GR3-E3-011

| Field | Value |
|---|---|
| Date | 2026-07-16 |
| Camera | Ricoh GR III, firmware Ver.2.00 |
| Firmware environment | standalone `gr3-sticks3` |
| Startup behavior | booted directly into the GR III profile with no camera selector |
| First-pair input | six digits entered on the StickS3 using A increment, B next, and A hold submit |
| Security behavior | code submitted through the authenticated keyboard-input pairing path; code was not printed or persisted |
| User result | pairing reported successful |
| Evidence level | E3 integrated first-pair UI path on one GR III Ver.2.00 body |

## Experiment GR3-E3-012

| Field | Value |
|---|---|
| Date | 2026-07-16 |
| Camera | Ricoh GR III, firmware Ver.2.00 |
| Firmware environment | standalone `gr3-sticks3` |
| Initial state | LiveView running, camera then powered off; Power/Operation evidence entered Guard |
| User input | one Button A press at Guard |
| Startup transient | first BLE attempt ended with `BLE lost during security` while the camera was waking |
| Fixed behavior | manual-wake override kept the same wake request active and automatically retried without restoring Guard |
| Recovery | second internal BLE attempt authenticated, Operation Mode confirmed `CAPTURE`, cached Wi-Fi connected, HTTP props succeeded and LiveView reopened |
| Recovery time | approximately 21 seconds from the single A press to `PREVIEW_RUNNING` in this sample |
| Evidence level | E3 integrated single-press wake regression on one GR III Ver.2.00 body |

## Experiment record template

```text
Evidence ID:
Date:
Camera model:
Camera firmware:
Project commit:
Diagnostic environment:
Camera initial state:
Observed identity/properties:
Observed result:
Failure/timeout behavior:
Redacted log file:
Evidence level:
Notes:
```

Do not commit Wi-Fi passwords, bond keys, session tokens, full BLE addresses,
or packet captures containing reusable secrets.
