#!/usr/bin/env python3
import hashlib
import json
import os
import struct
import subprocess
from pathlib import Path

XNU = Path(os.environ.get('XNU_SRC', '/root/k90-port/xnu26-pkr110'))
XNUDEPS = Path(os.environ.get('XNUDEPS', '/root/k90-port/xnu26-deps'))
MOD = Path(os.environ.get('USBCDC_DIR', str(Path(__file__).resolve().parents[2] / 'usbcdc')))
OUT_DIR = Path(os.environ.get('USBCDC_OUT_DIR', str(XNUDEPS / 'build/usbcdc')))
C_RECORD = Path(os.environ.get(
    'USBCDC_C_RECORD',
    str(XNU / 'BUILD/obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json'),
))
CCTOOLS = os.environ.get('CCTOOLS', '/opt/arm64e-tools/bin')
CCTOOLS_LIB = os.environ.get('CCTOOLS_LIB', str(Path(CCTOOLS).parent / 'lib'))
CLANG_DIR = os.environ.get('XNU_CLANG_DIR', '/usr/lib/llvm-19/bin')


def sha256_path(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as f:
        while chunk := f.read(1 << 20):
            h.update(chunk)
    return h.hexdigest()


def build_c_cmd(cpo_path: Path, src: Path, obj: Path, includes: list[Path]) -> tuple[list[str], str]:
    raw_cpo = cpo_path.read_text()
    cpo = json.loads(raw_cpo[: raw_cpo.find('}') + 1])
    orig_args = cpo['arguments']
    cxx_only = (
        '-fapple-kext', '-fno-rtti', '-fno-exceptions', '-fno-threadsafe-statics',
        '-fcxx-modules', '-fvisibility-inlines-hidden', '-fsized-deallocation',
        '-fno-c++-static-destructors', '-fc++-static-destructors=none',
    )
    cmd = [orig_args[0]]
    skip_next = False
    for i, arg in enumerate(orig_args):
        if skip_next:
            skip_next = False
            continue
        if i == 0:
            continue
        if arg in ('-xc', '-xc++', '-w'):
            continue
        if arg in ('-x', '-o'):
            skip_next = True
            continue
        if arg == '-Xclang' and i + 1 < len(orig_args) and orig_args[i + 1].startswith('-W') and not orig_args[i + 1].startswith('-Wno-'):
            skip_next = True
            continue
        if (arg.startswith('-W') and not arg.startswith('-Wno-')) or arg == cpo['file'] or arg == cpo['output'] or arg.startswith('-fsanitize'):
            continue
        if arg in cxx_only or arg.startswith(('-std=', '-stdlib=', '--driver-mode=', '--ld-path=')):
            continue
        cmd.append(arg)
    cmd[1:1] = ['--driver-mode=gcc', '-x', 'c', '-std=gnu11', '-ffreestanding']
    for inc in includes:
        cmd.extend(['-I', str(inc)])
    cmd.extend(['-I', str(XNU / 'osfmk')])
    cmd.extend([
        '-DQUD_SOC_HEADER="soc/Sm8750.h"',
        '-DXNU_QCOM_USB_DEBUG=1',
        '-DQUD_LOADER_RETURN_REBOOT=1',
        '-mgeneral-regs-only',
        '-Wall', '-Wextra', '-Werror',
        '-Wno-unused-parameter',
        '-Wno-missing-include-dirs',
        '-Wno-missing-field-initializers',
        '-Wno-missing-designated-field-initializers',
        str(src), '-o', str(obj),
    ])
    return cmd, cpo['directory']


def audit_macho(object_path: Path) -> None:
    data = object_path.read_bytes()
    magic, cpu, subtype, kind, count, _ = struct.unpack_from('<6I', data)
    if (magic, cpu, kind) != (0xfeedfacf, 0x100000c, 1) or subtype not in (0, 0x80000002):
        raise SystemExit(
            f'Unexpected Mach-O object header in {object_path.name}: '
            f'magic={magic:#x} cpu={cpu:#x} subtype={subtype} kind={kind}'
        )


def main() -> int:
    if not C_RECORD.is_file():
        raise SystemExit(f'Missing osfmk compile record: {C_RECORD} (build kernel osfmk once first)')
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env['PATH'] = f"{XNUDEPS}/host/bin:{CLANG_DIR}:{CCTOOLS}:" + env.get('PATH', '')
    env['LD_LIBRARY_PATH'] = f"{CCTOOLS_LIB}:" + env.get('LD_LIBRARY_PATH', '')
    env['LC_ALL'] = 'C'

    sources = [
        MOD / 'soc/QcomUsbPrepare.c',
        MOD / 'soc/QcomUsbQualify.c',
        MOD / 'soc/QcomUsbBypass.c',
        MOD / 'soc/QcomUsbDmaDomain.c',
        MOD / 'soc/QcomSm8750PhyStub.c',
        MOD / 'usb/Dwc3.c',
        MOD / 'kernel/QcomXnuUsbDebug.c',
        MOD / 'kernel/QcomUsbScreenshot.c',
    ]
    includes = [MOD, MOD / 'include', MOD / 'soc', MOD / 'usb', MOD / 'kernel']
    for req in sources:
        if not req.is_file():
            raise SystemExit(f'Missing source: {req}')

    objs = []
    for src in sources:
        obj = OUT_DIR / (src.stem + '.o')
        cmd, cwd = build_c_cmd(C_RECORD, src, obj, includes)
        subprocess.run(cmd, cwd=cwd, env=env, check=True)
        audit_macho(obj)
        objs.append(obj)

    archive = OUT_DIR / 'libPkr110UsbCdc.a'
    archive.unlink(missing_ok=True)
    libtool_bin = str(XNUDEPS / 'host/bin/libtool')
    subprocess.run([libtool_bin, '-static', '-o', str(archive), *(str(o) for o in objs)], env=env, check=True)

    nm_bin = str(XNUDEPS / 'host/bin/nm')
    defined = subprocess.check_output([nm_bin, '-gU', str(archive)], env=env, text=True)
    req_syms = (
        '_qcom_usb_debug_init',
        '_qcom_usb_debug_boot_cpu',
        '_qcom_usb_debug_write',
        '_qcom_usb_debug_putc',
        '_qcom_usb_debug_poll',
        '_qcom_usb_debug_poll_active',
        '_qcom_usb_debug_control_start',
        '_qcom_usb_debug_panic_drain',
        '_qcom_usb_debug_register_framebuffer',
        '_qcom_usb_debug_get_status',
        '_qcom_usb_debug_wait_drained',
        '_qcom_usb_debug_stop',
        '_qcom_usb_data_read',
        '_qcom_usb_data_write',
    )
    for req_sym in req_syms:
        if req_sym not in defined:
            raise SystemExit(f'Missing symbol {req_sym} in {archive}')
    arch_sha = sha256_path(archive)
    print(f'PKR110_USBCDC_ARCHIVE_READY sha256={arch_sha} members={len(objs)} out={archive}')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
