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

## 2. Manual Wi-Fi/live-view probe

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

## 3. Automatic BLE/Wi-Fi/live-view probe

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

## 4. Experimental full-screen firmware

`universal-sticks3` is the default user firmware. Its startup screen selects
GR III or GR IV before BLE is initialized. Short-press Button A to move the
highlight and hold Button A to confirm. The selector never auto-enters a
profile; it powers the StickS3 off after two minutes without input. The last
selection is remembered, but still requires confirmation on the next boot.

```bash
pio run -e universal-sticks3
pio run -e universal-sticks3 --target upload
pio device monitor --baud 115200
```

`gr3-sticks3` remains available as a direct GR III development environment
without the startup selector:

```bash
pio run -e gr3-sticks3
pio run -e gr3-sticks3 --target upload
pio device monitor --baud 115200
```

The universal firmware and the dedicated environments use separate GR III and
GR IV application-profile NVS namespaces. NimBLE bond data is reused, so an
already authenticated GR III normally reconnects without another passkey. If
the camera requests a new passkey, enter the six digits shown on the camera
over USB serial.

Safety boundary:

- WLAN activation and credential reads use only the E3-verified GR III UUIDs;
- power-state, operation-mode and power-notification semantics are disabled;
- Button A shows a disabled message and does not send a shutter write;
- full BLE addresses and Wi-Fi identifiers are redacted in this environment's
  serial logs.

## Result interpretation

| Result | Meaning | Next action |
|---|---|---|
| `GR3INV_END,status=ok` | GATT metadata captured | compare with GR IV and register GR III E2 evidence |
| `scan_failed` | camera not advertised/recognized | verify camera Bluetooth state and advertising name |
| `connect_failed` | connection, pairing, or encryption failed | inspect camera prompt and security log |
| `GR3WIFI_END,status=ok` | HTTP live-view and at least one JPEG frame work | reuse upstream Wi-Fi/MJPEG path |
| `GR3AUTO_END,status=ok` | authenticated BLE, AP control, HTTP and JPEG framing all work | integrate the GR III protocol profile |
| `props_ok=0` with frames | props differs but live-view works | make props optional or GR3-specific |
| `liveview_http_failed` | endpoint/path/session differs | capture response metadata with a narrower HTTP probe |
| `no_complete_frames` | HTTP opened but stream framing differs | inspect content type/boundary and byte framing |
