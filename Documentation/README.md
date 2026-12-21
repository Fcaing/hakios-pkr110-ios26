# Documentation

Structured technical documentation for the **OnePlus Ace 5 Pro (`pkr110` / SM8750)** iOS 26.6.2 (23G90 / XNU 12377.121.6) port.

| Document | Contents |
|---|---|
| [architecture.md](architecture.md) | Boot chain, XNU 12377 subsystems, display/GPU pipeline, radio stack & userland architecture |
| [building.md](building.md) | Building XNU 12377, `usbcdc`, `xnuloader`, and packing AVB boot images |
| [flashing.md](flashing.md) | Safe RAM-boot testing (`fastboot boot`) and persisting to `boot_b` (**never** touch `boot_a`) |
| [boot-args.md](boot-args.md) | Verified Stage 58i kernel command line and tunable reference |
| [hardware-bringup.md](hardware-bringup.md) | Subsystem-by-subsystem bringup summary (Display, GPU, Wi-Fi 7, BT, Cellular, Audio, Camera, GPS, Power) |
| [known-issues.md](known-issues.md) | Honest root-cause documentation for residual unfixed issues |
| [troubleshooting.md](troubleshooting.md) | Passive diagnostics via `COM4`, `COM5`/`hot.py`, `sysctl`, and `bb_ctl` |
| [history/](history/) | Chronological bringup notes from Stages 1–57 (Chinese) |

| [PKR110-iOS26-Guide.pdf](PKR110-iOS26-Guide.pdf) | Illustrated Chinese PDF guide (architecture, GPT shrink/restore, Windows flowchart, launcher table & disclaimer) |
| [../DISCLAIMER.md](../DISCLAIMER.md) | Bilingual risk/consequence matrix and formal legal disclaimer |
