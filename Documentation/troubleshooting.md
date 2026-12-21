# Troubleshooting & Passive Diagnostics

## Live Checks via `COM5` (`hot.py`)

Space `hot.py --port COM5` calls by at least **600–800 ms**.

```powershell
# Connectivity & uptime
python scripts/windows/hot.py --port COM5 ping

# Cellular / QMI / DMS status
python scripts/windows/hot.py --port COM5 sysctl kern.annibale.modem_qmi_slots
python scripts/windows/hot.py --port COM5 sysctl kern.annibale.modem_loc_status
python scripts/windows/hot.py --port COM5 sysctl kern.annibale.modem_state
python scripts/windows/hot.py --port COM5 sysctl kern.annibale.cellular_bars
python scripts/windows/hot.py --port COM5 sysctl kern.annibale.cellular_rat
python scripts/windows/hot.py --port COM5 sysctl kern.annibale.cellular_operator
python scripts/windows/hot.py --port COM5 run /sbin/ifconfig pdp_ip0

# Display, thermal & bootargs
python scripts/windows/hot.py --port COM5 sysctl kern.bootargs
python scripts/windows/hot.py --port COM5 sysctl kern.annibale.display_activity
python scripts/windows/hot.py --port COM5 sysctl kern.annibale.cpufreq_batt_therm_lvl

# Panic check (should be 0 B or missing)
python scripts/windows/hot.py --port COM5 stat /private/var/db/panic.log
python scripts/windows/hot.py --port COM5 stat /private/var/log/panic.log

# Key daemons
python scripts/windows/hot.py --port COM5 ps
```

## Interpreting `kern.annibale.modem_qmi_slots`

Healthy Stage 58i output looks like:
```text
uim=1(0:90) dms=1(0:111) nas=1(0:82) wds=1(0:92) voice=1(0:80) wms=1(0:106) loc=1(0:122) wda=1(0:94) dpm=1(0:88) imss=1(0:136)
```
If `dms=0(0:0)` ever occurs, check `COM4` for `annibale-modem: QRTR re-lookup missing svc=0x02` and `annibale-modem: GLINK` error/resync lines. You can also query the live QRTR table via `/annibale/bin/bb_ctl qrtr` (prints to `COM4`).

## Common Pitfalls

- **`hot.py` fails right after `fastboot boot`:** Wait at least 28 s before polling `COM5` so `xnuloader` and XNU USB DWC3 enumeration complete cleanly.
- **`cmdline too long`:** Keep custom cmdline `< 934` characters (loader adds an 89-byte prefix into a 1024-byte buffer).
- **Backup files in ramdisk staging:** Never leave `.bak*` files inside the APFS staging tree before running `mkapfs.py`.
