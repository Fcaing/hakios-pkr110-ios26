# Boot Arguments Reference (Stage 58i)

The verified Stage 58i kernel command line is **870 characters** (must remain `< 934` chars to leave room for `xnuloader`'s 89-byte prefix within the 1024-byte limit):

```text
rootdev=md0 root_apfs=ufs_darwin ufs=2 ufs_native=1 ufs_write=1
launchd_unsecure_cache=1 cpus=8 bootcpu=2 small_cores_after=0
adreno8=23 adreno8_pause=0 adreno8_watch=0 adreno8_keep=1 adreno8_speed=14
adreno8_secure_preflight=4 metal=1 metal_gpu2=1 cpufreq=1
fb_threads=4 fb_pri=92 fb_dpu_scale=1 dadascan_zc=1 gpu_coherent=1
autounlock=1 fb_flip=2 fb_beat=0 fb_hz=120 fb_ca_hz=120 dl_max=1
fbwidth=1290 fbheight=2796 fbpitch=460
touchscreen=3 buttons=2 battery=2 cam=5 frontcamrot=270
bt=4 pcie_bt_en=1 pcie=10 pcie_power=1 pcie_peach=1 pcie_sleep_clock=board
pcie_smps_hpm=1 pcie_aop_pdc=1 pcie_rddm=1
wifi_hostcap=1 wifi_mlo=1 wifi_station=1 wifi_max_mhz=5900 wifi_ba=1 wifi_quiet=1
modem=3 bb=1 qcom-usb-debug=1 qcom-usb-ctl=1
m2v-dyn-fb=1 tu-autotune=4 tu-rt-h=0 psci_idle=1 fb_idle_probe=3
ufs_native_auto_hibern8=1 psci_cl5=1 gpu-prime-delay=35 c0off=1 fb_queue=1
```

## Critical Tokens — Do Not Remove

| Token(s) | Purpose |
|---|---|
| `qcom-usb-debug=1 qcom-usb-ctl=1` | Dual-CDC USB debug (`COM4` serial log + `COM5` `hotd`) |
| `modem=3 bb=1` | MPSS/IPA v5.5 boot and AppleBaseband/QMUX bridge for `CommCenter` |
| `bt=4 pcie_bt_en=1` | QCC2072 SE14 UART Bluetooth at 3.2 Mbaud |
| `cam=5 frontcamrot=270` | Front Sony IMX471 camera with proper rotation |
| `gpu-prime-delay=35 c0off=1` | Safe Adreno 830 bringup timing & core0 handling |
| `m2v-dyn-fb=1 tu-autotune=4` | Restores **98.6% GMEM** (`prefer_gmem`) and dynamic framebuffer sizing |
| `fb_beat=0 fb_queue=1` | Smooth 120 Hz pacing with zero-copy flip queue |
| `fbwidth=1290 fbheight=2796` | Logical resolution scaled via DPU `QSEED3LITE` to 1264×2780 |

## Avoided Tokens

- **Do NOT** set `tu-autotune=0` (disables GMEM tuning, causes heavy GPU slowdown).
- **Do NOT** add `caenv=CA_DISABLE_INLINE_SDFS=1` or `caenv=CA_DISABLE_FILTER_MERGING=1` (tested and unnecessary; Liquid Glass renders without opaque black boxes).
