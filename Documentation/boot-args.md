# 内核启动参数参考（Stage 58i）

已验证的 Stage 58i 内核命令行长度为 **870 字符**（必须严格 **< 934 字符**，以便为 `xnuloader` 的 89 字节前缀在 1024 字节缓冲区内留出空间）：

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

## 关键参数（请勿删除）

| 参数 | 作用说明 |
|---|---|
| `qcom-usb-debug=1 qcom-usb-ctl=1` | 启用 Dual-CDC USB 调试（`COM4` 串口日志 + `COM5` `hotd`） |
| `modem=3 bb=1` | 启动 MPSS / IPA v5.5 并桥接 AppleBaseband / QMUX 供 `CommCenter` 使用 |
| `bt=4 pcie_bt_en=1` | 启用 QCC2072 SE14 UART 蓝牙（3.2 Mbaud） |
| `cam=5 frontcamrot=270` | 启用前置 Sony IMX471 摄像头并修正 270° 旋转方向 |
| `gpu-prime-delay=35 c0off=1` | 保证 Adreno 830 启动时序与大核初始化稳定 |
| `m2v-dyn-fb=1 tu-autotune=4` | 恢复 **98.6% GMEM**（`prefer_gmem`）与动态帧缓冲尺寸 |
| `fb_beat=0 fb_queue=1` | 开启零拷贝翻转队列并稳定 120 Hz 帧率节奏 |
| `fbwidth=1290 fbheight=2796` | 逻辑分辨率，由 DPU `QSEED3LITE` 硬件缩放到物理 1264×2780 |

## 禁止使用的参数

- **不要**设置 `tu-autotune=0`（会关闭 GMEM 调优，导致 GPU 明显掉帧变慢）。
- **不要**添加 `caenv=CA_DISABLE_INLINE_SDFS=1` 或 `caenv=CA_DISABLE_FILTER_MERGING=1`（实测非必需且会引入额外开销）。
