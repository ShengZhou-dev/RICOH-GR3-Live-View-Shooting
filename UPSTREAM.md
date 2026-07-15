# Upstream and modification notice

This repository is a modified development baseline derived from:

- Project: `sky18Dragon/RICOH-GR-Live-View-Shooting`
- Repository: <https://github.com/sky18Dragon/RICOH-GR-Live-View-Shooting>
- Baseline commit: `b74c29cc0830c7d76fed4fe81da113219e1cf0c8`
- Baseline date: 2026-07-13
- License: GNU General Public License v3.0

Modifications started on 2026-07-15 for experimental Ricoh GR III firmware
Ver.2.00 compatibility. The original GR IV behavior remains the reference
baseline. GR III protocol support is not claimed until validated on hardware.

Initial modifications:

- added a no-GATT-write BLE metadata inventory environment;
- added a BLE-independent manual Wi-Fi/live-view probe environment;
- added identifier redaction for the BLE inventory build;
- documented the evidence and hardware-test workflow.

