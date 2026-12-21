# 给 PKR110 做一个 SM8750 的 UEFI 起点

`hakios-port/README.md` §5 说过：Darwin 上机缺的不是代码，是 `fastboot boot` 之后第一段把机器初始化成
UEFI 的固件。这份文档记录这一段是怎么补起来的、做到哪一步了。

## 1. 为什么是 uefi-sheng，不是 Mu-Silicium

[GIT-LINCC/nx789j-hakios-ios26](https://github.com/GIT-LINCC/nx789j-hakios-ios26)（红魔 10 Pro，**SM8750 /
Adreno 830**，和这台 OnePlus Ace 5 Pro 同 SoC 同 GPU）的 `README` 写明它的 UEFI 基线是
`UniXNU/uefi-sheng @ 66421cb`。而 uefi-sheng 的 `Silicon/Qualcomm/` 里已经有：

| 包 | SoC | 说明 |
| --- | --- | --- |
| `PakalaPkg` | **SM8750（8 Elite / Sun）** | 正是这台手机的 SoC |
| `KaanapaliPkg` | SM8850（8 Elite Gen 5） | 下一代，不是这台 |

`Platforms/OnePlus/dodgePkg`（OnePlus 13，codename dodge）就是基于 `PakalaPkg` 的平台包，
`dodge.dsc` 里写着 `!include PakalaPkg/PakalaPkg.dsc.inc`，`Status.md` 里它的 UEFI 状态是
Display ✅ / Internal Storage ✅ / Side Buttons ✅ / USB Device ✅ / Mass Storage ✅。
**也就是说 SM8750 的 UEFI 起点在这个上游里已经存在，缺的只是一个属于 PKR110 的平台包。**

## 2. 驱动从手机自己的固件里取

`uefi_a` 分区（5 242 880 字节）里装的是这块板子的原厂 UEFI。用 nx789j 仓库的
`scripts/uefi/extract-uefi-drivers.py` 可以按 FFS/UI 段名把 DXE 驱动挖出来：

```sh
# 只读：dump 分区
adb exec-out su -c 'dd if=/dev/block/by-name/uefi_a bs=1M 2>/dev/null' > phone/uefi_a.img
md5sum phone/uefi_a.img      # 18eedb14b6a60caa2002844202098f87，与手机端一致

python3 scripts/extract-uefi-drivers.py \
  --image phone/uefi_a.img \
  --layout out/uefi-drivers \
  --dxe-inc <uefi-sheng>/Platforms/OnePlus/dodgePkg/Include   # 要哪些模块，由平台包的 .inc 决定
```

镜像里有 `firmware volume at 0x1000, 0x2a8000 bytes`、206 个 FFS 文件。用 dodge 的
`APRIORI.inc/DXE.inc/RAW.inc`（675 行）当清单，结果：

```
referenced by Include: 58 recovered, 0 not in the image, 0 without a module body
```

**58 个驱动一个不缺**：`DisplayDxe`、`UFSDxe`、`ClockDxe`、`CmdDbDxe`、`DDRInfoDxe`、`ICBDxe`、
`GpiDxe`、`PmicDxe`、`I2CDxe`、`TLMMDxe`、`TsensDxe`、`RpmhDxe`、`RscDxe`、`SmemDxe`、`IPCCDxe`、
`SPMIDxe`、`UsbfnDwc3Dxe`、`XhciDxe` …（完整列表见提取日志）。连面板配置
`sprconfig_dsi_panel_*.xml` 都在里面。

两个一开始被判"不在镜像里"的模块其实是**映射问题**，不是真的缺：

| 固件里的 UI 名 | 平台包引用的 INF | 处理 |
| --- | --- | --- |
| `EnvDxeEnhanced` | `EnvDxe/EnvDxeEnhanced.inf` | 去掉上游 `UI_TO_INF` 里那条把它改写成 `EnvDxe` 的旧映射 |
| `Qup` | `QupDxe/QupDxe.inf` | 增加一条 `'Qup': 'QupDxe'` |

改完就是 58/58。本仓库留了一份修好的副本：`scripts/extract-uefi-drivers.py`。

## 3. 平台包骨架

```sh
cd <uefi-sheng>
cp -r Platforms/OnePlus/dodgePkg Platforms/OnePlus/pkr110Pkg
sed -i 's/dodge/pkr110/g; s/Dodge/Pkr110/g' Platforms/OnePlus/pkr110Pkg/{DeviceBuild.py,Include/*.inc,pkr110.dsc,pkr110.fdf}
mv Platforms/OnePlus/pkr110Pkg/FdtBlob/sm8750-oneplus-dodge.dtb \
   Platforms/OnePlus/pkr110Pkg/FdtBlob/sm8750-oneplus-pkr110.dtb
cp Resources/Configs/dodge.toml Resources/Configs/pkr110.toml
cp Platforms/OnePlus/pkr110Pkg/FdtBlob/sm8750-oneplus-pkr110.dtb Resources/DTBs/pkr110.dtb

# 驱动：dodge 的 84 个（含 OnePlus 专有 OplusFpgaDxe / OplusS4ResetDxe / QRKSDxe …）
# 再用我们自己固件里提的同名模块覆盖（我们的是这块板子的真实版本）
cp -r Binaries/dodge Binaries/pkr110
cp -r out/uefi-drivers/Binaries/*/QcomPkg/Drivers/. Binaries/pkr110/QcomPkg/Drivers/
cp -r out/uefi-drivers/Binaries/*/RawFiles/. Binaries/pkr110/RawFiles/
```

`pkr110.toml` 沿用 dodge 的关键值（与 `MemoryMapLib.c` 里的布局一致）：

```toml
[boot_shim]
requires_kernel_header = true
[uefi_fd]
base = 0xA7100000
size = 0x300000
[boot_image_kernel]
kernel_compression = "gzip"
append_dtb         = true
[boot_image]
header_version = 4
```

## 4. 构建

环境（WSL Ubuntu 24.04）：

```sh
apt-get install -y gcc-aarch64-linux-gnu uuid-dev nasm acpica-tools mono-complete device-tree-compiler
python3 -m venv /root/uefi-venv
/root/uefi-venv/bin/pip install -i https://pypi.tuna.tsinghua.edu.cn/simple -r pip-requirements.txt
git submodule update --init --depth 1 --jobs 4      # Binaries / Mu_Basecore / Common/Mu …
git config --global url."https://gh-proxy.com/https://github.com/".insteadOf "https://github.com/"
/root/uefi-venv/bin/stuart_update -c Platforms/OnePlus/pkr110Pkg/DeviceBuild.py
```

构建：

```sh
/root/uefi-venv/bin/python build_uefi.py -d pkr110 -r DEBUG
```

三个坑，都记在这里：

1. **`-r RELEASE` 编不过**：`Silicon/Silicium/SiliciumPkg/Sec/Sec.c` 无条件调用
   `BaseDebugLibSerialPortConstructor()`，而 `SiliciumPkg.dsc.inc` 在 RELEASE 下把 `DebugLib` 映射成
   `BaseDebugLibNull`（DEBUG 才映射成 `BaseDebugLibSerialPort`），于是
   `lld-link: error: undefined symbol: BaseDebugLibSerialPortConstructor`。**用 DEBUG 构建**（顺带把日志打到屏幕）。
2. `ERROR - Dependency 'mu_nasm' is not met` → 装 `mono-complete` 后 `stuart_update` 才过（NuGet 要 mono）。
3. `The Device DTB is Missing in "Resources/DTBs"!` → 把 `FdtBlob/sm8750-oneplus-pkr110.dtb` 复制成
   `Resources/DTBs/pkr110.dtb`。

产物：

| 文件 | 大小 | 说明 |
| --- | --- | --- |
| `Mu-pkr110.img` | 1 343 488 B | 可直接 `fastboot boot` 的 Android boot 镜像（`ANDROID!`，header v4） |
| `Build/pkr110Pkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd` | 3 145 728 B | 纯 UEFI 固件卷，正好 `0x300000` |

## 5. 真机第一次试

```sh
fastboot boot out/uefi-pkr110-debug.img
Sending 'boot.img' (1312 KB)   OKAY [  0.035s]
Booting                        OKAY [  0.336s]
```

之后 110 秒内 `fastboot devices` 与 `adb devices` **都为空** —— 设备既没有回到 Android，也没有留在
fastboot。这说明 bootloader 收下了镜像并把控制权交出去了（否则会立刻回到 fastboot 或重启），
BootShim → UEFI 这一段已经在跑，只是还没有东西可启动，也没有退出路径。

下一步要看的是屏幕：`DisplayDxe` 有没有把面板点亮（我们的 `Binaries/pkr110` 里 `DisplayDxe` 是这块板子
原厂的那一份，`USE_CUSTOM_DISPLAY_DRIVER = 0`）。屏幕有画面 = UEFI 起点成功，之后才轮到
`loader.efi` + Darwin payload；黑屏则先查 `MemoryMapLib` 的 `UEFI_FD`/`Display_Reserved` 是否与 PKR110 的
XBL 布局一致（现在这两行是从 OnePlus 13 抄来的）。

> 这一步只写 RAM，不碰任何分区；长按电源 10 秒即可回到 Android。
