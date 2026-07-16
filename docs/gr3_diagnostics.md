# GR III Ver.2.00 diagnostics

These diagnostic builds are deliberately separate from the normal GR IV
firmware. Do not flash the default `m5stack-sticks3` environment onto GR III
for protocol testing: that environment contains verified GR IV writes.

## 1. BLE inventory

### Safety boundary

The `gr3-ble-inventory` environment:

- scans for a Ricoh camera;
- connects and may create/refresh a BLE bond;
- negotiates an encrypted link;
- discovers services, characteristics, descriptors, properties, and handles;
- does not read characteristic values;
- does not perform GATT writes.

Pairing itself changes bond state on the camera and StickS3. If necessary,
remove the pairing later from the camera menu.

### Build, upload, monitor

```bash
pio run -e gr3-ble-inventory
pio run -e gr3-ble-inventory --target upload
pio device monitor --baud 115200
```

Before starting or pressing Button A to retry:

1. close the Ricoh phone app;
2. enable Bluetooth on the GR III;
3. enter the camera's pairing/connection menu if required;
4. watch the camera screen for a pairing confirmation;
5. copy everything from `GR3INV_BEGIN` through `GR3INV_END`.

BLE addresses are masked in this build. Characteristic values, Wi-Fi
credentials, and bond keys are never printed.

## 2. Read-only control-surface probe

The `gr3-control-probe` environment checks externally documented GR III
candidate UUIDs against the target camera. It reads only Camera Power and
Operation Mode, records characteristic properties, and checks whether the
Shooting Operation Request exists and is writable. It performs no GATT writes
and cannot trigger the shutter. Existing BLE bonds are preserved.

```bash
pio run -e gr3-control-probe
pio run -e gr3-control-probe --target upload
pio device monitor --baud 115200
```

Before running, turn the camera on, enable Bluetooth, and close Image Sync. A
previously bonded camera should reconnect without another code. If the camera
does request a new code, enter the six digits shown on the camera over USB
serial. Retain only the redacted `GR3CTRL_BEGIN` through `GR3CTRL_END` output.

The UUID candidates come from the independent
[`ricoh-gr-bluetooth-api`](https://github.com/dm-zharov/ricoh-gr-bluetooth-api)
reverse-engineering reference. They remain disabled in the normal GR III
profile until this target-camera probe supplies local evidence.

## 3. Controlled one-shot probe

Run `gr3-shutter-probe` only after the read-only control probe has confirmed
the target surface. This diagnostic never takes a photo automatically. It
requires a fresh Camera Power value of `1`, a fresh Operation Mode value of
`0`, a writable Operation Request, and a continuous two-second Button A hold.
It permits only one AF capture write per boot and does not write the GR IV
Shooting Flavor pre-command.

```bash
pio run -e gr3-shutter-probe
pio run -e gr3-shutter-probe --target upload
pio device monitor --baud 115200
```

Point the camera at a safe test scene and return it to the normal capture view.
If the StickS3 shows `ARMED`, hold Button A for two seconds. Confirm both the
physical shutter response and whether a new image was saved. Power-cycle the
StickS3 before any retry so each boot remains a single-attempt experiment.

## 4. Manual Wi-Fi/live-view probe

### Safety boundary

The `gr3-wifi-probe` environment does not initialize BLE. It asks for Wi-Fi
credentials over USB serial, keeps them in RAM for the connection attempt,
disables Wi-Fi persistence, and clears the temporary strings after use.
Credentials are not compiled into the firmware or printed in logs.

The probe uses the DHCP gateway as the camera endpoint, then checks the
upstream project's `/v1/props` and `/v1/liveview` behavior. It records only
HTTP outcome and JPEG frame sizes; it does not save image contents.

### Build, upload, monitor

```bash
pio run -e gr3-wifi-probe
pio run -e gr3-wifi-probe --target upload
pio device monitor --baud 115200
```

Test procedure:

1. manually enable Wi-Fi on the GR III;
2. open the serial monitor;
3. enter SSID and press Enter;
4. enter the password and press Enter (input is not repeated in logs);
5. copy everything from `GR3WIFI_BEGIN` through `GR3WIFI_END`.

If the prompt was missed, press Button A to restart the probe.

## 5. Automatic BLE/Wi-Fi/live-view probe

The `gr3-ble-wifi-probe` environment exercises only the GR III WLAN UUIDs
captured from the target camera. It discovers characteristics by UUID, requires
an authenticated bond, reads credentials into RAM, writes Network Type from
`0` to `1`, joins the camera AP, checks `/v1/props` and `/v1/liveview`, then
restores Network Type to `0` if the probe enabled it.

```bash
pio run -e gr3-ble-wifi-probe
pio run -e gr3-ble-wifi-probe --target upload
pio device monitor --baud 115200
```

Pairing procedure:

1. remove an obsolete `RICOH-StickS3` entry from the camera if present;
2. select Execute Pairing on the GR III;
3. start the probe, or press Button A to retry;
4. when the camera displays six digits, enter them in the USB serial monitor;
5. retain only the redacted `GR3AUTO_BEGIN` through `GR3AUTO_END` log.

The StickS3 must advertise keyboard-input I/O capability. A display/confirm
capability can negotiate a Just Works bond that is encrypted but not
authenticated; the GR III then rejects protected WLAN reads.

## 6. Standalone GR III user firmware

`gr3-sticks3` is the default user firmware. It boots directly into the verified
GR III profile and has no GR III / GR IV startup selector.

```bash
pio run -e gr3-sticks3
pio run -e gr3-sticks3 --target upload
pio device monitor --baud 115200
```

When the camera requests first-pair authentication, its six-digit code is
entered directly on the StickS3. Short Button A increments the selected digit,
short Button B selects the next digit, and holding Button A for about one
second submits the code. Selection wraps, so earlier digits can be corrected.
The code is cleared after submission and is not persisted or logged. Six
digits followed by Enter over USB serial remains a development fallback.

`universal-sticks3` remains available as an optional GR III / GR IV selector
build for compatibility testing and development:

```bash
pio run -e universal-sticks3
pio run -e universal-sticks3 --target upload
pio device monitor --baud 115200
```

The universal firmware and the dedicated environments use separate GR III and
GR IV application-profile NVS namespaces. NimBLE bond data is reused, so an
already authenticated GR III normally reconnects without another passkey.

Safety boundary:

- WLAN activation and credential reads use only the E3-verified GR III UUIDs;
- power-state, operation-mode, power-notification and manual-wake semantics use
  the E3-verified GR III UUID profile;
- short Button B sends focus-only HTTP and silently reopens LiveView; short
  Button A sends the E3-verified `NO_AF` Operation Request without the GR IV
  Shooting Flavor pre-write;
- full BLE addresses and Wi-Fi identifiers are redacted in this environment's
  serial logs.

## Result interpretation

| Result | Meaning | Next action |
|---|---|---|
| `GR3INV_END,status=ok` | GATT metadata captured | compare with GR IV and register GR III E2 evidence |
| `GR3CTRL_END,status=ok` | candidate control surface checked without writes | correlate state reads, then prepare a separately gated shutter probe |
| `GR3SHUTTER_END,status=write_ok` | one guarded Operation Request write completed | confirm physical capture and saved image before enabling the GR III profile |
| `scan_failed` | camera not advertised/recognized | verify camera Bluetooth state and advertising name |
| `connect_failed` | connection, pairing, or encryption failed | inspect camera prompt and security log |
| `GR3WIFI_END,status=ok` | HTTP live-view and at least one JPEG frame work | reuse upstream Wi-Fi/MJPEG path |
| `GR3AUTO_END,status=ok` | authenticated BLE, AP control, HTTP and JPEG framing all work | integrate the GR III protocol profile |
| `props_ok=0` with frames | props differs but live-view works | make props optional or GR3-specific |
| `liveview_http_failed` | endpoint/path/session differs | capture response metadata with a narrower HTTP probe |
| `no_complete_frames` | HTTP opened but stream framing differs | inspect content type/boundary and byte framing |
