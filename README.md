# <img src="resources/logo.png" width="32" height="32" align="center"> EnergyMe-Local

## Changes to upstream
- **Local**: Make it run completely without internet
  - Fix watchdog to run without internet
  - Remove AWS/MQTT cloud stack
  - Remove Cloud OTA and AWS IoT Jobs
  - Remove GitHub firmware update check
  - Remove Public NTP servers and public internet probes (use local instead)
  - Remove Open-source telemetry
  - Remove Gateway/tunnel/collector cloud dependencies
  - Remove Internet-update UI/code paths
- **WiFi**: Improve Wifi connector by selecting the AP with highest signal
- **Login**: Fix Login Popup Refresh every 5s

## License

This project contains both software and hardware components:

- **Software**: Licensed under the [GNU General Public License v3.0](LICENSE) (GPL-3.0)
- **Hardware**: Licensed under the [CERN Open Hardware Licence Version 2 - Strongly Reciprocal](LICENSE-HARDWARE) (CERN-OHL-S-2.0)

See the respective license files for full details.
