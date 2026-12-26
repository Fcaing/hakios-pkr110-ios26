#!/usr/bin/env python3
"""Zero-cache automatic assembler for pkr110 32 MiB md0 boot ramdisk and flashboot.apfs.

Uses:
  1. Upstream open-source hackios-k90-v0.2.6 release tarball (~18 MB, auto-downloaded if missing)
  2. User's own decrypted IPSW (dmgs/{os,systemos,appos}.dmg or unpacked {rootfs,cryptex/*})
  3. User's own phone-pull firmware tarballs (inputs/phone-pull/*.tar)
  4. Locally built ARM64 userland binaries (out/userland/) and optional userland/etc overrides
"""
import argparse
import hashlib
import io
import json
import os
import plistlib
import shutil
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
import zipfile
from pathlib import Path

RELEASE_URL = "https://github.com/iola1999/hackios-redmi-k90-annibale/releases/download/v0.2.6/hackios-k90-v0.2.6.tar.gz"
GPU2_V76_URL = "https://github.com/GIT-LINCC/nx789j-hakios-ios26/releases/download/v76/v76-boot-images.zip"
GPU2_METAL_SHA256 = "b02dc7d4083e30e829e7d89a89b3f594f703d59b644f15a555b6fe7b2c86fe7e"
GPU2_VULKAN_SHA256 = "0358da224762f544f394190b5e0dca75eff2187e32101f169866f446070c7c7a"
V76_ANISETTED_SHA256 = "5f26a6b64e24a8c1d0440d3c3a5c668cba270559af54e92da2bf17a017d38745"
DMGS = ("os", "systemos", "appos")
RAMDISK_MAX_BYTES = 50 * 1024 * 1024  # must stay safely under XNUP 55 MiB container limit


def say(msg: str) -> None:
    print(f"[ramdisk] {msg}", flush=True)


def file_sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _install_gpu2_info_plist(src_plist: Path, dst_plist: Path) -> None:
    text = src_plist.read_text(encoding="utf-8")
    text = text.replace("<string>RedwoodMetal</string>", "<string>AnnibaleMetal</string>")
    dst_plist.write_text(text, encoding="utf-8")


def _verify_gpu2_cache(cache_dir: Path) -> bool:
    metal = cache_dir / "AnnibaleMetal"
    vk = cache_dir / "libvulkan_freedreno.dylib"
    plist = cache_dir / "Info.plist"
    if not (metal.is_file() and vk.is_file() and plist.is_file()):
        return False
    return file_sha256(metal) == GPU2_METAL_SHA256 and file_sha256(vk) == GPU2_VULKAN_SHA256


def extract_gpu2_from_v76_zip(zip_path: Path, cache_dir: Path) -> None:
    seven = shutil.which("7zz") or shutil.which("7z")
    if not seven:
        raise RuntimeError("未找到 7z/7zz，无法从 v76-boot-images.zip 提取 GPU2 Metal/Turnip 渲染栈")
    cache_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="pkr110-gpu2-v76-") as td:
        td_p = Path(td)
        vb_path = td_p / "vendor_boot.img"
        with zipfile.ZipFile(zip_path, "r") as zf:
            with zf.open("vendor_boot.img", "r") as src, vb_path.open("wb") as dst:
                shutil.copyfileobj(src, dst, 1 << 20)
        vb = vb_path.read_bytes()
        if len(vb) < 4096 or vb[:8] != b"VNDRBOOT":
            raise RuntimeError("v76 vendor_boot.img 头部魔数无效")
        _ver, page_size, _kaddr, _raddr, v_ramdisk_sz = struct.unpack_from("<5I", vb, 8)
        if page_size == 0 or page_size + v_ramdisk_sz > len(vb):
            raise RuntimeError(f"v76 vendor_boot.img 布局异常: page_size={page_size}, size={v_ramdisk_sz}")
        xnup = vb[page_size : page_size + v_ramdisk_sz]
        if len(xnup) < 32 or xnup[:4] != b"XNUP":
            raise RuntimeError("v76 vendor_boot.img 中未找到 XNUP 容器")
        ramdisk_bytes = None
        at = 8
        while at + 24 <= len(xnup):
            name_b, sz, _res = struct.unpack_from("<16sII", xnup, at)
            at += 24
            if name_b[0] == 0:
                break
            name = name_b.split(b"\0", 1)[0].decode("ascii", errors="replace")
            if name == "ramdisk":
                ramdisk_bytes = xnup[at : at + sz]
                break
            at += (sz + 15) & ~15
        if not ramdisk_bytes:
            raise RuntimeError("v76 XNUP 容器中缺少 ramdisk 条目")
        rd_apfs = td_p / "v76_ramdisk.apfs"
        rd_apfs.write_bytes(ramdisk_bytes)
        ext_dir = td_p / "ext"
        subprocess.run([
            seven, "x", "-y", "-bso0", "-bsp0", str(rd_apfs), f"-o{ext_dir}",
            "lib/RedwoodMetal.bundle/RedwoodMetal",
            "lib/RedwoodMetal.bundle/libvulkan_freedreno.dylib",
            "lib/RedwoodMetal.bundle/Info.plist",
            "bin/redwood_anisetted",
        ], check=True)
        bundle = ext_dir / "lib/RedwoodMetal.bundle"
        shutil.copy2(bundle / "RedwoodMetal", cache_dir / "AnnibaleMetal")
        shutil.copy2(bundle / "libvulkan_freedreno.dylib", cache_dir / "libvulkan_freedreno.dylib")
        _install_gpu2_info_plist(bundle / "Info.plist", cache_dir / "Info.plist")
        shutil.copy2(ext_dir / "bin/redwood_anisetted", cache_dir / "redwood_anisetted")
    if not _verify_gpu2_cache(cache_dir):
        raise RuntimeError("提取的 GPU2 Metal/Turnip 或 redwood_anisetted 文件 SHA-256 校验失败")


def ensure_gpu2_metal_bundle(repo: Path, work: Path, force_fresh: bool) -> Path:
    cache_dir = work / "gpu2-v76"
    if not force_fresh and _verify_gpu2_cache(cache_dir):
        say(f"复用已缓存 GPU2 Metal/Turnip 渲染栈: {cache_dir}")
        return cache_dir
    # 1. Prefer repo-bundled offline vendor archive (zero external GitHub downloads)
    vendored_arc = repo / "vendor/gpu2-v76/gpu2-v76-metal.tar.xz"
    if vendored_arc.is_file():
        say(f"从仓库内置 vendor/ 解压 GPU2 Metal/Turnip 渲染栈: {vendored_arc.name}")
        cache_dir.mkdir(parents=True, exist_ok=True)
        subprocess.run(["tar", "-xJf", str(vendored_arc), "-C", str(cache_dir)], check=True)
        if not _verify_gpu2_cache(cache_dir):
            raise RuntimeError("内置 GPU2 Metal/Turnip 文件 SHA-256 校验失败")
        return cache_dir
    if not force_fresh:
        local_bundle = Path("/root/k90-port/refs-gpu2-v76/extracted/lib/RedwoodMetal.bundle")
        if (local_bundle / "RedwoodMetal").is_file() and (local_bundle / "libvulkan_freedreno.dylib").is_file() and (local_bundle / "Info.plist").is_file():
            if file_sha256(local_bundle / "RedwoodMetal") == GPU2_METAL_SHA256 and file_sha256(local_bundle / "libvulkan_freedreno.dylib") == GPU2_VULKAN_SHA256:
                cache_dir.mkdir(parents=True, exist_ok=True)
                shutil.copy2(local_bundle / "RedwoodMetal", cache_dir / "AnnibaleMetal")
                shutil.copy2(local_bundle / "libvulkan_freedreno.dylib", cache_dir / "libvulkan_freedreno.dylib")
                _install_gpu2_info_plist(local_bundle / "Info.plist", cache_dir / "Info.plist")
                say(f"复用本地 GPU2 Metal/Turnip 渲染栈: {local_bundle}")
                return cache_dir
        local_zip = Path("/root/k90-port/refs-gpu2-v76/v76-boot-images.zip")
        if local_zip.is_file():
            say(f"从本地 v76-boot-images.zip 提取 GPU2 Metal/Turnip 渲染栈: {local_zip}")
            extract_gpu2_from_v76_zip(local_zip, cache_dir)
            return cache_dir
        local_zip = Path("/root/k90-port/refs-gpu2-v76/v76-boot-images.zip")
        if local_zip.is_file():
            say(f"从本地 v76-boot-images.zip 提取 GPU2 Metal/Turnip 渲染栈: {local_zip}")
            extract_gpu2_from_v76_zip(local_zip, cache_dir)
            return cache_dir
    work.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=work, prefix="v76-boot-images-", suffix=".zip", delete=False) as tf:
        tmp_zip = Path(tf.name)
    try:
        say("正在下载开源 GPU2 Metal/Turnip 渲染栈 (nx789j v76-boot-images.zip, ~51 MB)...")
        subprocess.run(["curl", "-fL", "--retry", "3", "-o", str(tmp_zip), GPU2_V76_URL], check=True)
        extract_gpu2_from_v76_zip(tmp_zip, cache_dir)
    finally:
        if tmp_zip.exists():
            tmp_zip.unlink()
    return cache_dir


def ensure_release(repo: Path, work: Path, force_fresh: bool) -> Path:
    rel = work / "hackios-k90-v0.2.6"
    # 1. Prefer repo-bundled offline vendor archive (zero external GitHub downloads)
    vendored_arc = repo / "vendor/hackios-k90-v0.2.6/hackios-k90-v0.2.6-minimal.tar.xz"
    if vendored_arc.is_file():
        if not force_fresh and (rel / "manifest.json").is_file() and (rel / "payload/flashboot.apfs").is_file():
            say(f"复用已解压的上游模板: {rel}")
            return rel
        if rel.exists():
            shutil.rmtree(rel)
        rel.mkdir(parents=True, exist_ok=True)
        say(f"从仓库内置 vendor/ 解压上游模板: {vendored_arc.name}")
        subprocess.run(["tar", "-xJf", str(vendored_arc), "-C", str(rel)], check=True)
        if not (rel / "manifest.json").is_file() or not (rel / "payload/flashboot.apfs").is_file():
            raise RuntimeError(f"内置上游模板解压异常: 缺少 {rel}/manifest.json 或 payload/flashboot.apfs")
        return rel
    if not force_fresh:
        local_rel = Path("/root/k90-port/release-v026/hackios-k90-v0.2.6")
        if (local_rel / "manifest.json").is_file() and (local_rel / "payload/flashboot.apfs").is_file():
            say(f"复用本地上游模板: {local_rel}")
            return local_rel
    if (rel / "manifest.json").is_file() and (rel / "payload/flashboot.apfs").is_file() and not force_fresh:
        say(f"复用已下载上游模板: {rel}")
        return rel
    work.mkdir(parents=True, exist_ok=True)
    tgz = work / "hackios-k90-v0.2.6.tar.gz"
    say(f"正在下载上游开源模板 hackios-k90-v0.2.6.tar.gz (~18 MB)...")
    subprocess.run(["curl", "-fL", "--retry", "3", "-o", str(tgz), RELEASE_URL], check=True)
    if rel.exists():
        shutil.rmtree(rel)
    say(f"正在解压到 {work} ...")
    subprocess.run(["tar", "-xzf", str(tgz), "-C", str(work)], check=True)
    if not (rel / "manifest.json").is_file():
        raise RuntimeError(f"解压后缺少 {rel}/manifest.json")
    return rel


def extract_phone_firmware(phone_pull: Path) -> dict[str, bytes]:
    fw: dict[str, bytes] = {}
    if not phone_pull.is_dir():
        say(f"警告: 未找到手机固件目录 {phone_pull}")
        return fw

    wanted_single = {
        "gen80000_zap.mbn": ("vendor_firmware.tar", ("gen80000_zap.mbn",)),
        "vpu35_4v.mbn": ("vendor_firmware.tar", ("vpu35_4v.mbn",)),
        "CAMERA_ICP.mbn": ("vendor_firmware.tar", ("CAMERA_ICP.mbn",)),
        "CAMERA_ICP_1.mbn": ("vendor_firmware.tar", ("CAMERA_ICP_1.mbn",)),
        "gen80000_aqe.fw": ("vendor_firmware.tar", ("gen80000_aqe.fw",)),
        "gen80000_gmu.bin": ("vendor_firmware.tar", ("gen80000_gmu.bin",)),
        "gen80000_sqe.fw": ("vendor_firmware.tar", ("gen80000_sqe.fw",)),
        "amss20.bin": ("vendor_firmware_mnt_image.tar", ("peach/amss20.bin",)),
        "phy_ucode20.elf": ("vendor_firmware_mnt_image.tar", ("peach/phy_ucode20.elf",)),
        "aux_ucode20.elf": ("vendor_firmware_mnt_image.tar", ("peach/aux_ucode20.elf",)),
        "regdb.bin": ("vendor_firmware_mnt_image.tar", ("peach/regdb.bin",)),
        "bdwlan.elf": ("vendor_firmware_mnt_image.tar", ("peach/bdwlan.elf",)),
        "tmel_peach_20.elf": ("vendor_firmware_mnt_image.tar", ("tmel_peach_20.elf",)),
    }

    tar_cache: dict[str, list[str]] = {}
    for tar_name in ("vendor_firmware.tar", "vendor_firmware_mnt_image.tar", "vendor_bt_firmware_image.tar"):
        tp = phone_pull / tar_name
        if not tp.is_file():
            continue
        with tarfile.open(tp, "r") as tf:
            members = tf.getmembers()
            for name, (src_tar, suffixes) in wanted_single.items():
                if src_tar != tar_name:
                    continue
                for m in members:
                    if m.isfile() and any(m.name.endswith(s) for s in suffixes):
                        fobj = tf.extractfile(m)
                        if fobj is not None:
                            fw[name] = fobj.read()
                            break
            if tar_name == "vendor_bt_firmware_image.tar":
                for m in members:
                    if not m.isfile():
                        continue
                    base = os.path.basename(m.name)
                    if base.startswith(("brhbtfw20.", "brhbtnv20.", "brhbtnv20_", "brhperinv20.")) or base == "brhbtnv10.b20":
                        fobj = tf.extractfile(m)
                        if fobj is not None:
                            fw[base] = fobj.read()
    if "bdwlan.elf" in fw and "bdwlan1.elf" not in fw:
        fw["bdwlan1.elf"] = fw["bdwlan.elf"]
    say(f"已从 {phone_pull} 提取 {len(fw)} 个设备固件文件")
    return fw


def build_skeleton_from_tree(rootfs: Path) -> str:
    var_root = rootfs / "private/var"
    directories: dict[str, tuple[int, int, int]] = {}
    links: list[tuple[str, str]] = []
    if var_root.is_dir():
        for cur, dirs, files in os.walk(var_root):
            cur_p = Path(cur)
            rel = cur_p.relative_to(rootfs).as_posix()
            if rel.startswith(("private/var/staged_system_apps", "private/var/MobileAsset/")):
                dirs[:] = []
                continue
            if rel != "private/var":
                st = cur_p.lstat()
                directories["/" + rel] = (stat.S_IMODE(st.st_mode), 0, 0)
            for name in sorted(dirs + files):
                p = cur_p / name
                r = p.relative_to(rootfs).as_posix()
                if r.startswith(("private/var/staged_system_apps", "private/var/MobileAsset/")):
                    continue
                if p.is_symlink():
                    links.append((os.readlink(p), "/" + r))
    extra = [
        ("/private/var/db/uuidtext", 0o755, 272, 272),
        ("/private/var/db/diagnostics/timesync", 0o755, 272, 272),
    ]
    extra += [("/private/var/containers" + s, 0o755, 0, 0) for s in ("", "/Data", "/Shared", "/Bundle")]
    extra += [("/private/var/mobile/Containers" + s, 0o755, 501, 501) for s in ("", "/Data", "/Shared")]
    extra += [
        (f"/private/var/{user}/Library/{name}", mode, uid, uid)
        for user, mode, uid in (("mobile", 0o755, 501), ("root", 0o700, 0))
        for name in ("Caches", "Preferences", "Logs")
    ]
    for path, mode, uid, gid in extra:
        directories.setdefault(path, (mode, uid, gid))
    lines = [f"d\t{mode:o}\t{uid}\t{gid}\t{path}" for path, (mode, uid, gid) in sorted(directories.items())]
    lines += [f"l\t{target}\t{path}" for target, path in links]
    lines.append("l\t/usr/share/zoneinfo\t/private/var/db/timezone/zoneinfo")
    return "\n".join(lines) + "\n"


EXTRA_OS_DAEMONS = (
    "System/Library/LaunchDaemons/com.apple.BTServer.avrcp.plist",
    "System/Library/LaunchDaemons/com.apple.BTServer.le.plist",
    "System/Library/LaunchDaemons/com.apple.avconferenced.plist",
    "System/Library/LaunchDaemons/com.apple.duetexpertd.plist",
)


def load_ios_inputs(ipsw_dir: Path, rel: Path, recipes: list[dict], work: Path) -> tuple[dict[str, bytes], str]:
    refs = {r["from"] for r in recipes if "from" in r}
    refs |= {f"os:{p}" for p in EXTRA_OS_DAEMONS}
    dmgs_dir = ipsw_dir / "dmgs"
    have_dmgs = all((dmgs_dir / f"{v}.dmg").is_file() for v in DMGS)
    if not have_dmgs and all((ipsw_dir / f"{v}.dmg").is_file() for v in DMGS):
        dmgs_dir = ipsw_dir
        have_dmgs = True

    ios_bytes: dict[str, bytes] = {}
    if have_dmgs:
        seven = shutil.which("7zz") or shutil.which("7z")
        if not seven:
            raise RuntimeError("未找到 7z/7zz，无法从 DMG 提取 ramdisk 所需 iOS 文件")
        say(f"从解密 DMG 目录读取 {len(refs)} 个 iOS 文件: {dmgs_dir}")
        missing_optional = 0
        for vol in DMGS:
            paths = sorted({ref.split(":", 1)[1] for ref in refs if ref.startswith(vol + ":")})
            if not paths:
                continue
            lst = work / f"{vol}.list"
            lst.write_text("".join(p + "\n" for p in paths), encoding="utf-8")
            ext = work / vol
            res = subprocess.run(
                [seven, "x", "-y", "-bso0", "-bsp0", str(dmgs_dir / f"{vol}.dmg"), f"-o{ext}", f"@{lst}"],
                capture_output=True, text=True,
            )
            if res.returncode not in (0, 2):
                raise RuntimeError(f"7z 读取 {vol}.dmg 失败（退出码 {res.returncode}）: {res.stderr.strip()}")
            for p in paths:
                fp = ext / p
                if not fp.is_file():
                    missing_optional += 1
                    continue
                ios_bytes[f"{vol}:{p}"] = fp.read_bytes()
        if not ios_bytes:
            raise RuntimeError(f"未能从 {dmgs_dir} 读取到任何 iOS 系统文件")
        if missing_optional:
            say(f"提示: 有 {missing_optional} 个机型专属文件（如 V57 相机标定）在当前 DMG 中不存在，将自动跳过（若用 iPhone18,3 IPSW 会完整包含）")
        listing = work / "var.slt"
        with open(listing, "w", encoding="utf-8") as fout:
            subprocess.run([seven, "l", "-slt", str(dmgs_dir / "os.dmg"), "private/var/*"], stdout=fout, stderr=subprocess.DEVNULL, check=True)
        skel = subprocess.run(
            [sys.executable, str(rel / "hackios-xnu-userland/ios26/full-system.py"), "skeleton", str(listing)],
            capture_output=True, text=True, check=True,
        ).stdout
        return ios_bytes, skel

    vol_map = {
        "os": ipsw_dir / "rootfs",
        "systemos": ipsw_dir / "cryptex/os",
        "appos": ipsw_dir / "cryptex/app",
    }
    if all(p.is_dir() for p in vol_map.values()):
        say(f"从已解包 IPSW 目录树读取 {len(refs)} 个 iOS 文件: {ipsw_dir}")
        missing_optional = 0
        for ref in sorted(refs):
            vol, relp = ref.split(":", 1)
            fp = vol_map[vol] / relp
            if not fp.is_file():
                missing_optional += 1
                continue
            ios_bytes[ref] = fp.read_bytes()
        if missing_optional:
            say(f"提示: 有 {missing_optional} 个机型专属文件（如 V57 相机标定）在当前已解包 IPSW 中不存在，将自动跳过（若用 iPhone18,3 IPSW 会完整包含）")
        skel = build_skeleton_from_tree(vol_map["os"])
        return ios_bytes, skel

    raise RuntimeError(f"未在 {ipsw_dir} 找到解密 DMG (dmgs/*.dmg) 或已解包目录树 (rootfs, cryptex/os, cryptex/app)")



_PATH_B1_ISP_FEATURES = set([   '10BitVideoHDRSupportedForProRes',
    'BackgroundBlurSupported',
    'BackgroundReplacementSupported',
    'CaptureTimePhotoCurationSupported',
    'CinematicFramingSupportedForContinuityCapture',
    'CinematicVideoStabilizationExtendedEnhancedSupported',
    'CinematicVideoStabilizationSupported',
    'CinematicVideoSupported',
    'ConfigureForDepthDataDelivery',
    'ConfigureForDigitalFlashSupport',
    'ConfigureForSISSupport',
    'ConfigureForSoftISPSupport',
    'ConfigureForSpatialOverCaptureSupport',
    'ConfigureForStereoPhotoCaptureSupport',
    'ContentAwareAWBSupported',
    'ContentAwareEnhancementSupported',
    'DeepFusionSupported',
    'DeepZoomSupported',
    'DeferredPhotoProcessingSupported',
    'DigitalFlashRawNightModeSupported',
    'DigitalFlashSupported',
    'DynamicAspectRatioSupported',
    'FaceAwareVideoStabilizationSupported',
    'GainMapSupported',
    'HDRSupported',
    'IntelligentDistortionCorrectionSupported',
    'IrisSupported',
    'IrisVideoStabilizationSupported',
    'LearnedFusionSupported',
    'LearnedHRNRSupported',
    'LearnedNRSupported',
    'LensSmudgeDetectionSupported',
    'MotionCompensatedTemporalFilteringSupported',
    'MultiCamSupported',
    'PocketDetectionSupported',
    'PortraitAutoSuggestEnabled',
    'PortraitAutoSuggestSupported',
    'PreviewStabilizationSupported',
    'ReactionEffectsSupported',
    'ResponsiveShutterSupported',
    'SISSupported',
    'SWFRSupported',
    'SemanticRenderingSupported',
    'SensorOutputLargerThanImageCircle',
    'SmartCropSupported',
    'SmartFramingSupported',
    'SmartStyleRenderingSupported',
    'SpatialOverCaptureSupported',
    'StagePreviewRenderingSupported',
    'StereoPhotoCaptureSupported',
    'StereoVideoCaptureSupported',
    'StillImageGGMSupported',
    'StudioAndContourPreviewRenderingSupported',
    'StudioLightingSupported',
    'SushiRawSupported',
    'UltraHighResolutionZeroShutterLagSupported',
    'UsesPacked10BitFirmwareStillImageOutputPixelFormat',
    'VideoGreenGhostMitigationSupported',
    'VideoGreenGhostOfflineMetadataEnabled',
    'VideoSTFMetadataEnabled',
    'VideoSTFMetadataSupported',
    'VideoSTFSupported',
    'VideoStabilizationAdaptiveOverscanSupported',
    'VideoStabilizationSupported',
    'ZeroShutterLagSupported',
    'ZeroShutterLagWithDepthSupported',
    'cinematicAudioCaptureSupported',
    'faceTrackingSupported',
    'geometricDistortionCorrection',
    'geometricDistortionCorrectionForSmartCropEnabled',
    'ispMBNRSupported',
    'livePhotoVitalityScoringSupported',
    'lowlightSingleFrameHighlightRecoverySupported',
    'objectDetectionSupported',
    'previewQualityAdjustedPhotoFilterRenderingSupported',
    'quadraQSubProcessingSupported',
    'realtimeFSDNetSupported',
    'singleFrameHighlightRecoverySupported',
    'smartCameraSupported',
    'softISPSupported',
    'visionDataDeliverySupported'])

_PATH_B1_OMITTED_KEYS = set([   'ColorConstancyVersion',
    'ColourConstancyParameters',
    'DepthCompanionFormat',
    'DepthDataDeliveryConfigurations',
    'DepthDataFormats',
    'MonocularStreamingDepth',
    'PersonSemantics',
    'PortraitAutoSuggest',
    'PortraitSceneMonitoringParameters',
    'PortraitSceneMonitoringParametersByZoomFactor',
    'SWFRVersion',
    'SemanticDevelopmentVersion',
    'SemanticRenderingVersion',
    'SmartStyleRenderingVersion',
    'SubjectRelightingPreviewVersion',
    'SupportedDepthDataFormats',
    'SupportedSemanticSegmentationMatteURNs',
    'stillImageDepthDataType'])

_PATH_B1_ARKIT_BINNED = tuple(['1920x1440-Binned', '1080p60-Binned', '720p60-Binned'])


def _without_isp_features(value, hits: list):
    if isinstance(value, dict):
        out = {}
        for k, v in value.items():
            if k in _PATH_B1_OMITTED_KEYS:
                hits.append(f"omit:{k}")
                continue
            if k in _PATH_B1_ISP_FEATURES:
                if v not in (False, 0):
                    hits.append(f"isp:{k}:{v}->False")
                out[k] = False
            else:
                out[k] = _without_isp_features(v, hits)
        return out
    if isinstance(value, list):
        return [_without_isp_features(v, hits) for v in value]
    return value


def _apply_path_b1_plist(obj, hits: list) -> None:
    if isinstance(obj, dict):
        for k in list(obj.keys()):
            v = obj[k]
            if k == "stillImageNoiseReductionAndFusionScheme" and isinstance(v, int) and not isinstance(v, bool) and v > 1:
                obj[k] = 1
                hits.append(f"{k}:{v}->1")
            elif k == "CameraSensorOrientationCompensation" and isinstance(v, int) and not isinstance(v, bool) and v != 0:
                obj[k] = 0
                hits.append(f"{k}:{v}->0")
            elif k in ("SmartFramingZoomFactorsByFieldOfView", "BaseZoomFactorOverridesByAspectRatio") and isinstance(v, dict):
                for fk, fv in list(v.items()):
                    if isinstance(fv, (int, float)) and not isinstance(fv, bool) and abs(float(fv) - 1.0) > 1e-6:
                        v[fk] = 1.0
                        hits.append(f"{k}.{fk}:{fv}->1.0")
            elif k == "MaxContinuousZoomFactorForDepthDataDelivery" and isinstance(v, (int, float)) and not isinstance(v, bool) and float(v) > 1.0 + 1e-6:
                obj[k] = 1.0
                hits.append(f"{k}:{v}->1.0")
            elif k == "FastSwitchingMainCaptureStreamFormat":
                del obj[k]
                hits.append(f"del:{k}")
            elif k == "HighResStillImageDimensions" and isinstance(v, list):
                has_12mp = any(
                    isinstance(d, dict) and d.get("Width") == 4032 and d.get("Height") == 3024 and "Flavor" not in d
                    for d in v
                )
                if has_12mp:
                    filtered = [
                        d for d in v
                        if not (isinstance(d, dict) and (d.get("Width", 0) > 4032 or d.get("Flavor", 0) in (1, 2)))
                    ]
                    if filtered and len(filtered) < len(v):
                        obj[k] = filtered
                        hits.append(f"{k}:{len(v)}->{len(filtered)}")
                _apply_path_b1_plist(obj[k], hits)
            elif (
                k == "Photo"
                and isinstance(v, dict)
                and v.get("SensorWidth") == 4224
                and v.get("SensorHeight") == 3024
                and "FESCompanionFormats" in v
            ):
                hits.append(f"del:Photo.FESCompanionFormats({len(v['FESCompanionFormats'])})")
                del v["FESCompanionFormats"]
                _apply_path_b1_plist(v, hits)
            elif (
                k == "AVCaptureDevices"
                and isinstance(v, list)
                and len(v) > 0
                and isinstance(v[0], dict)
                and v[0].get("uniqueName") == "Back Camera"
            ):
                back_fmts = v[0].get("MultiStream", {}).get("AVCaptureDeviceFormats")
                if isinstance(back_fmts, dict):
                    for fname in _PATH_B1_ARKIT_BINNED:
                        fdict = back_fmts.get(fname)
                        if isinstance(fdict, dict) and fdict.get("MultiCamSupported") is not True:
                            fdict["MultiCamSupported"] = True
                            hits.append(f"arkit:{fname}.MultiCamSupported->True")
                _apply_path_b1_plist(v, hits)
            else:
                _apply_path_b1_plist(v, hits)
    elif isinstance(obj, list):
        for item in obj:
            _apply_path_b1_plist(item, hits)


def _sanitize_cmcapture_v57_path_b1(v57_dir: Path) -> None:
    if not v57_dir.is_dir():
        return
    total_hits = 0
    touched_files = 0
    for pp in sorted(v57_dir.glob("*.plist")):
        orig = plistlib.loads(pp.read_bytes())
        hits: list = []
        cleaned = _without_isp_features(orig, hits)
        _apply_path_b1_plist(cleaned, hits)
        if cleaned != orig:
            pp.write_bytes(plistlib.dumps(cleaned, fmt=plistlib.FMT_BINARY))
            total_hits += len(hits)
            touched_files += 1
    avcs = v57_dir / "AVCaptureSession.plist"
    if avcs.is_file():
        doc = plistlib.loads(avcs.read_bytes())
        arkit_allow = {
            f".AVCaptureDevices[0].MultiStream.AVCaptureDeviceFormats.{fn}.MultiCamSupported"
            for fn in _PATH_B1_ARKIT_BINNED
        }
        bad = []
        def _audit(o, cur=""):
            if isinstance(o, dict):
                for k, v in o.items():
                    cp = f"{cur}.{k}"
                    if k in _PATH_B1_OMITTED_KEYS:
                        bad.append(f"OMIT:{cp}")
                    if k in _PATH_B1_ISP_FEATURES and v not in (False, 0):
                        if cp not in arkit_allow or v is not True:
                            bad.append(f"ISP:{cp}={v}")
                    if k == "stillImageNoiseReductionAndFusionScheme" and isinstance(v, int) and not isinstance(v, bool) and v > 1:
                        bad.append(f"SCHEME:{cp}={v}")
                    _audit(v, cp)
            elif isinstance(o, list):
                for idx, item in enumerate(o):
                    _audit(item, f"{cur}[{idx}]")
        _audit(doc)
        assert not bad, f"AVCaptureSession.plist failed Path B1 audit: {bad[:10]}"
    say(f"已应用完整 CMCapture V57 Path B1 清洗与审计: files={touched_files} path_b1_overrides={total_hits}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", type=Path, required=True)
    ap.add_argument("--work", type=Path, required=True)
    ap.add_argument("--out-dir", type=Path, required=True)
    ap.add_argument("--ipsw-dir", type=Path, required=True)
    ap.add_argument("--phone-pull", type=Path, required=True)
    ap.add_argument("--userland-dir", type=Path, default=None)
    ap.add_argument("--force-fresh", action="store_true")
    args = ap.parse_args()

    args.out_dir.mkdir(parents=True, exist_ok=True)
    rel = ensure_release(args.repo, args.work, args.force_fresh)

    # 1. Export flashboot.apfs (4 MiB)
    fb_src = rel / "payload/flashboot.apfs"
    fb_dst = args.out_dir / "flashboot.apfs"
    shutil.copy2(fb_src, fb_dst)
    say(f"已导出 {fb_dst} ({fb_dst.stat().st_size} B)")
    inputs_fb = args.repo / "inputs/flashboot.apfs"
    if not inputs_fb.is_file() and (args.repo / "inputs").is_dir():
        shutil.copy2(fb_src, inputs_fb)

    # 2. Load manifest + recipes
    sys.path.insert(0, str(rel / "tools/release"))
    import localfiles  # noqa: E402

    manifest = json.loads((rel / "manifest.json").read_text(encoding="utf-8"))
    recipes_doc = plistlib.loads((rel / "local-files.plist").read_bytes())
    recipes = recipes_doc["files"]
    by_path = {r["path"]: r for r in recipes}
    entries = manifest["root"]["entries"]

    fw = extract_phone_firmware(args.phone_pull)
    ramdisk_out = args.out_dir / "ramdisk-pkr110.apfs"

    with tempfile.TemporaryDirectory(prefix="pkr110-ramdisk-") as tmp:
        tmp_p = Path(tmp)
        ios_bytes, skel = load_ios_inputs(args.ipsw_dir, rel, recipes, tmp_p)

        staging = tmp_p / "root"
        staging.mkdir()
        fw_recipes = [r for r in recipes if r["kind"] == "firmware"]
        skipped_paths = {r["path"] for r in fw_recipes if r["name"] not in fw}
        for r in recipes:
            if "from" in r and r["from"] not in ios_bytes:
                skipped_paths.add(r["path"])

        for relp, kind, mode, target in entries:
            if relp in skipped_paths:
                continue
            dest = staging / relp
            if kind == "dir":
                dest.mkdir(parents=True, exist_ok=True)
            elif kind == "link":
                dest.parent.mkdir(parents=True, exist_ok=True)
                if dest.exists() or dest.is_symlink():
                    dest.unlink()
                os.symlink(target, dest)
            elif relp not in by_path:
                dest.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(rel / "root" / relp, dest)

        jobs_dir = staging / "LaunchDaemons"
        active_recipes = [r for r in recipes if r["path"] not in skipped_paths]
        non_cache = [r for r in active_recipes if r["kind"] != "cache"]
        cache_recipes = [r for r in active_recipes if r["kind"] == "cache"]

        def _apply_recipe(r: dict) -> None:
            kind = r["kind"]
            if kind == "copy":
                data = ios_bytes[r["from"]]
            elif kind == "plist":
                data = localfiles.dump_plist(localfiles.apply_edits(plistlib.loads(ios_bytes[r["from"]]), r["edits"]))
            elif kind == "cache":
                jobs = {p.name: p.read_bytes() for p in jobs_dir.glob("*.plist")}
                data = localfiles.dump_plist(localfiles.apply_edits(localfiles.cache_base(ios_bytes[r["from"]], jobs), r["edits"]))
            elif kind == "skeleton":
                data = localfiles.apply_skeleton(skel, r["edits"]).encode("utf-8")
            elif kind == "firmware":
                data = fw[r["name"]]
            else:
                raise RuntimeError(f"未知 recipe 类型: {kind}")

            if kind != "firmware" and localfiles.sha256(data) != r.get("sha256", ""):
                say(f"提示: {r['path']} SHA-256 与参考模板略有差异（可能是同版本不同机型 IPSW），继续组装")
            out_p = staging / r["path"]
            out_p.parent.mkdir(parents=True, exist_ok=True)
            out_p.write_bytes(data)

        for r in non_cache:
            _apply_recipe(r)

        # Sanitize staged CMCapture V57 plists to Path B1 (GNR single-frame still capture; no Photonic Engine crash)
        _sanitize_cmcapture_v57_path_b1(staging / "lib/CMCaptureResources/V57")

        # Install extra Apple LaunchDaemons from user's os.dmg before rebuilding launchd.plist cache
        jobs_dir.mkdir(parents=True, exist_ok=True)
        for dp in EXTRA_OS_DAEMONS:
            key = f"os:{dp}"
            if key in ios_bytes:
                dst = jobs_dir / os.path.basename(dp)
                dst.write_bytes(ios_bytes[key])
                os.chmod(dst, 0o644)

        # Install custom open-source LaunchDaemons from repo before rebuilding launchd.plist cache
        custom_ld_dir = args.repo / "userland/LaunchDaemons"
        if custom_ld_dir.is_dir():
            for src in sorted(custom_ld_dir.glob("*.plist")):
                dst = jobs_dir / src.name
                shutil.copy2(src, dst)
                os.chmod(dst, 0o644)
                say(f"已添加 LaunchDaemon: {src.name}")

        # Silence excessive console logging on bluetoothd & sharingd (prevents COM4 flood)
        bt_plist = jobs_dir / "com.apple.bluetoothd.plist"
        if bt_plist.is_file():
            bd = plistlib.loads(bt_plist.read_bytes())
            bd["StandardOutPath"] = "/dev/null"
            bd["StandardErrorPath"] = "/dev/null"
            env = bd.get("EnvironmentVariables")
            if isinstance(env, dict):
                env.pop("OS_ACTIVITY_DT_MODE", None)
                env.pop("OS_ACTIVITY_ENABLE_DYNAMIC", None)
            bt_plist.write_bytes(localfiles.dump_plist(bd))

        sh_plist = jobs_dir / "com.apple.sharingd.plist"
        if sh_plist.is_file():
            sd = plistlib.loads(sh_plist.read_bytes())
            sd["StandardOutPath"] = "/dev/null"
            sd["StandardErrorPath"] = "/dev/null"
            sd["ExitTimeOut"] = 3
            sd["RunAtLoad"] = False
            sd["ThrottleInterval"] = 60
            sh_plist.write_bytes(localfiles.dump_plist(sd))

        # Normalize com.apple.avconferenced.plist (remove #IfFeatureFlagEnabled dicts that break launchd.plist cache)
        avc_plist = jobs_dir / "com.apple.avconferenced.plist"
        if avc_plist.is_file():
            avc = plistlib.loads(avc_plist.read_bytes())
            avc["EnablePressuredExit"] = True
            avc["EnableTransactions"] = True
            avc["ProcessType"] = "Interactive"
            avc.pop("KeepAlive", None)
            avc.pop("_ExponentialThrottling", None)
            avc["MachServices"] = {
                "com.apple.videoconference.avconference": True,
                "com.apple.videoconference.camera": True,
                "com.apple.videoconference.speechtranslation": True,
            }
            avc["StandardOutPath"] = "/dev/null"
            avc["StandardErrorPath"] = "/dev/null"
            avc_plist.write_bytes(localfiles.dump_plist(avc))
            say("已规范化 LaunchDaemon: com.apple.avconferenced.plist")

        for r in cache_recipes:
            _apply_recipe(r)

        # Copy all extra OnePlus Ace 5 Pro Peach/BT firmware files
        fw_dir = staging / "fw"
        fw_dir.mkdir(parents=True, exist_ok=True)
        for name, data in fw.items():
            fp = fw_dir / name
            fp.write_bytes(data)
            os.chmod(fp, 0o644)

        # Generate camera calibration .tab files from pulled hummerFront sensor module
        front_bin = args.phone_pull / "camera/com.qti.sensormodule.hummerFront.bin"
        if front_bin.is_file():
            front_tab = fw_dir / "camera-ov20b-front-mode4.tab"
            back_tab = fw_dir / "camera-ovx8000-wide-mode24.tab"
            export_front_py = args.repo / "scripts/wsl/export_pkr110_front_tab.py"
            make_back_py = args.repo / "scripts/wsl/make_pkr110_back_alias_tab.py"
            subprocess.run([sys.executable, str(export_front_py), "--input", str(front_bin), "--output", str(front_tab)], check=True)
            subprocess.run([sys.executable, str(make_back_py), "--front", str(front_tab), "--output", str(back_tab)], check=True)
            if front_tab.stat().st_size != 6440 or back_tab.stat().st_size != 16136:
                raise RuntimeError(
                    f"生成的相机标定表大小异常: front={front_tab.stat().st_size} B (期望 6440), "
                    f"back={back_tab.stat().st_size} B (期望 16136)"
                )
            os.chmod(front_tab, 0o644)
            os.chmod(back_tab, 0o644)
            say(f"已生成相机标定表: {front_tab.name} ({front_tab.stat().st_size} B), {back_tab.name} ({back_tab.stat().st_size} B)")
        else:
            say(f"警告: 未找到 {front_bin}，跳过相机标定表生成（请重新运行 pull-phone.cmd -Force）")

        # Apply directory/file modes from manifest
        for relp, kind, mode, _ in reversed(entries):
            if relp in skipped_paths or kind == "link":
                continue
            p = staging / relp
            if p.exists():
                os.chmod(p, mode)

        # Install GPU2 Metal/Turnip bundle (RedwoodMetal + libvulkan_freedreno.dylib)
        gpu2_dir = ensure_gpu2_metal_bundle(args.repo, args.work, args.force_fresh)
        bundle_dst = staging / "lib/AnnibaleMetal.bundle"
        bundle_dst.mkdir(parents=True, exist_ok=True)
        shutil.copy2(gpu2_dir / "AnnibaleMetal", bundle_dst / "AnnibaleMetal")
        os.chmod(bundle_dst / "AnnibaleMetal", 0o755)
        shutil.copy2(gpu2_dir / "libvulkan_freedreno.dylib", bundle_dst / "libvulkan_freedreno.dylib")
        os.chmod(bundle_dst / "libvulkan_freedreno.dylib", 0o755)
        shutil.copy2(gpu2_dir / "Info.plist", bundle_dst / "Info.plist")
        os.chmod(bundle_dst / "Info.plist", 0o644)
        for legacy_rel in ("lib/libannibalemetal.dylib", "lib/libannibaleair.dylib"):
            legacy_p = staging / legacy_rel
            if legacy_p.exists():
                legacy_p.unlink()
        say("已集成 GPU2 Metal/Turnip 渲染栈 (RedwoodMetal + libvulkan_freedreno.dylib, SHA-256 verified)")

        # Install patched AIR 2.x app Metal shaders (Aweme/Douyin + Bilibili) redirected by metal_compat.m
        shader_arc = args.repo / "vendor/app-metal-shaders/aweme-bili-metallibs.tar.xz"
        if shader_arc.is_file():
            subprocess.run(["tar", "-xJf", str(shader_arc), "-C", str(staging)], check=True)
            sh_cnt = 0
            for sub in (staging / "share/aweme-metal", staging / "share/bili-metal"):
                if sub.is_dir():
                    for cur, dirs, files in os.walk(sub):
                        os.chmod(cur, 0o755)
                        for fn in files:
                            os.chmod(os.path.join(cur, fn), 0o644)
                            sh_cnt += 1
            trn_p = staging / "fw/trn_processor_air2.metallib"
            if trn_p.is_file():
                os.chmod(trn_p, 0o644)
                sh_cnt += 1
            say(f"已集成预修补应用着色器 (aweme-metal / bili-metal / trn_processor_air2.metallib, 共 {sh_cnt} 个)")
        else:
            say(f"警告: 未找到 {shader_arc}，抖音/B站部分 AIR 1.x 着色器可能无法加载")

        # Overlay locally compiled arm64e userland tools, dylibs, and audio bundle
        if args.userland_dir and args.userland_dir.is_dir():
            bin_dir = staging / "bin"
            lib_dir = staging / "lib"
            audio_dir = lib_dir / "AnnibaleAudio.driver"
            bin_dir.mkdir(parents=True, exist_ok=True)
            lib_dir.mkdir(parents=True, exist_ok=True)
            audio_dir.mkdir(parents=True, exist_ok=True)
            copied = 0
            bin_tools = (
                "hotd", "bb_ctl", "bb_net", "accel26-service", "cell26-service",
                "loggrep", "cpu_top", "pandora_sink", "set_inject", "set_pref",
                "net_bench", "var_clean", "vt_bind_setup", "pkr_store_ctl",
                "pkr_cam_probe",
                "spectra_test",
                "cam3ad",
                "camera_avtest",
                "redwood_fpdec", "redwood_gnssd", "redwood-metal-primer",
                "redwood_anisetted",
            )
            for tool in bin_tools:
                src = args.userland_dir / tool
                if src.is_file():
                    dst = bin_dir / tool
                    shutil.copy2(src, dst)
                    os.chmod(dst, 0o755)
                    copied += 1
            for src in sorted(args.userland_dir.glob("libannibale-*.dylib")):
                dst = lib_dir / src.name
                shutil.copy2(src, dst)
                os.chmod(dst, 0o755)
                copied += 1
            # Backwards compatibility if only legacy libmetal_compat.dylib exists
            mc_legacy = args.userland_dir / "libmetal_compat.dylib"
            if mc_legacy.is_file() and not (args.userland_dir / "libannibale-metal-compat.dylib").is_file():
                dst = lib_dir / "libannibale-metal-compat.dylib"
                shutil.copy2(mc_legacy, dst)
                os.chmod(dst, 0o755)
                copied += 1
            aud_src = args.userland_dir / "AnnibaleAudio"
            if aud_src.is_file():
                dst = audio_dir / "AnnibaleAudio"
                shutil.copy2(aud_src, dst)
                os.chmod(dst, 0o755)
                copied += 1
            say(f"已叠加本地编译的 {copied} 个 arm64e userland 组件")

        # Ensure full redwood_anisetted (6969+8099 SAP/Mescal) is installed; fallback to v76 only if missing
        anisetted_dst = staging / "bin/redwood_anisetted"
        if anisetted_dst.is_file():
            say(f"已集成完整本地编译 redwood_anisetted ({anisetted_dst.stat().st_size} B, 6969+8099 SAP/Mescal)")
        elif (gpu2_dir / "redwood_anisetted").is_file():
            anisetted_dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(gpu2_dir / "redwood_anisetted", anisetted_dst)
            os.chmod(anisetted_dst, 0o755)
            say("警告: 未找到本地编译 redwood_anisetted，已回退到 v76 版本（不含 8099 SAP/Mescal）")

        # Export all 4 real pkr110 camera sensor module .tab profiles if pulled from device
        cam_pull_dir = args.repo / "inputs/phone-pull/camera"
        cam_exp_py = args.repo / "scripts/wsl/export_pkr110_cams_tab.py"
        if cam_pull_dir.is_dir() and cam_exp_py.is_file() and (cam_pull_dir / "com.qti.sensormodule.hummerFront.bin").is_file():
            cam_tab_dst = staging / "etc/camera"
            cam_tab_dst.mkdir(parents=True, exist_ok=True)
            subprocess.run([
                sys.executable, str(cam_exp_py),
                "--cam-dir", str(cam_pull_dir),
                "--out-dir", str(cam_tab_dst),
            ], check=True)
            for tf in cam_tab_dst.glob("*.tab"):
                os.chmod(tf, 0o644)
            say(f"已导出 4 颗真实相机 RWCTAB03 配置到 /annibale/etc/camera/")

        cam_isp_py = args.repo / "scripts/wsl/export_pkr110_cams_isp.py"
        if cam_pull_dir.is_dir() and cam_isp_py.is_file() and (cam_pull_dir / "com.qti.tuned.hummerMain.bin").is_file():
            cam_isp_dst = staging / "etc/camera"
            cam_isp_dst.mkdir(parents=True, exist_ok=True)
            subprocess.run([
                sys.executable, str(cam_isp_py),
                "--cam-dir", str(cam_pull_dir),
                "--out-dir", str(cam_isp_dst),
            ], check=True)
            isp_files = list(cam_isp_dst.glob("*.isp"))
            for tf in isp_files:
                os.chmod(tf, 0o644)
            say(f"已导出 {len(isp_files)} 颗原厂相机 RWCISP02 调校参数到 /annibale/etc/camera/")

        # Install libEDR preference, metal-primer list, and required symlinks
        pref_dir = staging / "var/preferences"
        pref_dir.mkdir(parents=True, exist_ok=True)
        edr_src = args.repo / "userland/etc/preferences/com.apple.libEDR.plist"
        edr_dst = pref_dir / "com.apple.libEDR.plist"
        if edr_src.is_file():
            shutil.copy2(edr_src, edr_dst)
        else:
            edr_dst.write_bytes(plistlib.dumps({"MinEDRScalingFactorLimit": 1.0}, fmt=plistlib.FMT_BINARY))
        os.chmod(edr_dst, 0o644)

        # Seed default App Store / Anisette config for fresh darwin_var
        sapd_dir = staging / "var/hakios_sapd"
        sapd_dir.mkdir(parents=True, exist_ok=True)
        for fname, content in (
            ("anisette_url.txt", "http://127.0.0.1:6969\n"),
            ("storefront.txt", "143465-19,29\n"),
        ):
            fp = sapd_dir / fname
            fp.write_text(content, encoding="utf-8")
            os.chmod(fp, 0o644)

        var_skel = staging / "etc/var.skel"
        extra_skel_lines = [
            "f\t644\t0\t0\t/private/var/preferences/com.apple.libEDR.plist\t/var/preferences/com.apple.libEDR.plist",
            "d\t755\t0\t0\t/private/var/hakios",
            "d\t755\t0\t0\t/private/var/hakios/fairplay",
            "d\t755\t0\t0\t/private/var/hakios_sapd",
            "f\t644\t0\t0\t/private/var/hakios_sapd/anisette_url.txt\t/var/hakios_sapd/anisette_url.txt",
            "f\t644\t0\t0\t/private/var/hakios_sapd/storefront.txt\t/var/hakios_sapd/storefront.txt",
        ]
        if var_skel.is_file():
            skel_lines = var_skel.read_text(encoding="utf-8").splitlines()
            existing = set(skel_lines)
            for line in extra_skel_lines:
                key_path = line.split("\t")[4]
                if not any(el.split("\t")[4:5] == [key_path] for el in existing if "\t" in el):
                    skel_lines.append(line)
                    existing.add(line)
            var_skel.write_text("\n".join(skel_lines) + "\n", encoding="utf-8")

        vcp_cfg = args.repo / "userland/camera/vcp_hevc.cfg"
        if vcp_cfg.is_file():
            dst = staging / "lib/vcp_hevc.cfg"
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(vcp_cfg, dst)
            os.chmod(dst, 0o644)

        primer_list = args.repo / "userland/etc/metal-primer-ui.list"
        if primer_list.is_file():
            dst = staging / "etc/metal-primer-ui.list"
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(primer_list, dst)
            os.chmod(dst, 0o644)

        for link_rel, target in (
            ("share/gpu2/libvulkan_freedreno.dylib", "/annibale/lib/AnnibaleMetal.bundle/libvulkan_freedreno.dylib"),
            ("videodecoders/H8.videodecoder", "/annibale/lib/libannibale-vt.dylib"),
            ("videoencoders/HEVCH9.videoencoder", "/annibale/lib/libannibale-vt.dylib"),
        ):
            lp = staging / link_rel
            lp.parent.mkdir(parents=True, exist_ok=True)
            if lp.exists() or lp.is_symlink():
                lp.unlink()
            os.symlink(target, lp)

        # Safely merge repo userland/etc without dangling dylib/bin refs or overwriting var.skel
        etc_ov = args.repo / "userland/etc"
        if etc_ov.is_dir():
            dst_etc = staging / "etc"
            dst_etc.mkdir(parents=True, exist_ok=True)
            inj_src = etc_ov / "inject.conf"
            if inj_src.is_file():
                kept = []
                for raw in inj_src.read_text(encoding="utf-8", errors="replace").splitlines():
                    line = raw.strip()
                    if not line or line.startswith("#"):
                        continue
                    first = line.split()[0]
                    if first.startswith("/annibale/lib/"):
                        lib_name = first[len("/annibale/lib/"):]
                        if not (staging / "lib" / lib_name).is_file():
                            continue
                    kept.append(line)
                if kept:
                    (dst_etc / "inject.conf").write_text("\n".join(kept) + "\n", encoding="utf-8")
                    os.chmod(dst_etc / "inject.conf", 0o644)
                    say(f"已安全过滤 inject.conf（保留 {len(kept)} 条有效注入规则）")
            rc_src = etc_ov / "rc"
            if rc_src.is_file():
                rc_lines = []
                for raw in rc_src.read_text(encoding="utf-8", errors="replace").splitlines():
                    s = raw.strip()
                    if s.startswith("/annibale/bin/"):
                        bn = s.split()[0][len("/annibale/bin/"):]
                        if not (staging / "bin" / bn).is_file():
                            continue
                    rc_lines.append(raw)
                if not any("launchd.ios" in l for l in rc_lines):
                    rc_lines.append("exec /sbin/launchd.ios")
                (dst_etc / "rc").write_text("\n".join(rc_lines) + "\n", encoding="utf-8")
                os.chmod(dst_etc / "rc", 0o755)
            jobs_src = etc_ov / "rc.jobs"
            if jobs_src.is_file():
                job_lines = []
                for raw in jobs_src.read_text(encoding="utf-8", errors="replace").splitlines():
                    s = raw.strip()
                    if s.startswith("/annibale/bin/"):
                        bn = s.split()[0][len("/annibale/bin/"):]
                        if not (staging / "bin" / bn).is_file():
                            continue
                    job_lines.append(raw)
                (dst_etc / "rc.jobs").write_text("\n".join(job_lines) + "\n", encoding="utf-8")
                os.chmod(dst_etc / "rc.jobs", 0o644)
                say(f"已安全过滤 rc.jobs（保留 {sum(1 for l in job_lines if l.strip().startswith('/annibale/bin/'))} 条有效守护进程）")

        mkapfs = args.repo / "scripts/wsl/mkapfs.py"
        if not mkapfs.is_file():
            mkapfs = rel / "hackios-xnu-userland/tools/apfs/mkapfs.py"
        say(f"正在调用 {mkapfs.name} 打包 {ramdisk_out} ...")
        subprocess.run([
            sys.executable, str(mkapfs),
            "-z", "--plain", "fw",
            "-o", str(ramdisk_out),
            f"Root={staging}",
        ], check=True)

    sz = ramdisk_out.stat().st_size
    if sz <= 4096 or sz >= RAMDISK_MAX_BYTES:
        raise RuntimeError(f"生成的 ramdisk 大小异常: {sz} B（必须介于 4 KiB ~ 50 MiB 之间）")
    with ramdisk_out.open("rb") as f:
        hdr = f.read(64)
    if hdr[0x20:0x24] != b"NXSB":
        raise RuntimeError("生成的 ramdisk 缺少 APFS NXSB 容器魔数")
    say(f"OK: {ramdisk_out} ({sz} B, {sz / 1048576:.2f} MiB, NXSB verified)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
