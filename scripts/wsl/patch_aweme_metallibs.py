#!/usr/bin/env python3
"""Batch-patch AIR 1.x incompatibilities across all Aweme.app .metallib files."""

import hashlib
import re
import shutil
import struct
import subprocess
import zipfile
from pathlib import Path

IPA_PATH = Path("/mnt/c/Users/Administrator/Downloads/抖音.com.ss.iphone.ugc.Aweme.(38.8.0).ipa")
OUT_ROOT = Path("/root/k90-port/root-m4-staging/share/aweme-metal")
TRN_FW_PATH = Path("/root/k90-port/root-m4-staging/fw/trn_processor_air2.metallib")

ITP_RE = re.compile(r"inttoptr\s*\(\s*i64\s+(-?\d+)\s+to\s+ptr\s+addrspace\(2\)\s*\)")
BUF_MD_RE = re.compile(r'(!\d+\s*=\s*!\{i32\s+(\d+),\s*!"air\.buffer",)(.*?\})')


def split_top_level(s: str):
    parts, cur, depth = [], [], 0
    for ch in s:
        if ch in "<({[":
            depth += 1
        elif ch in ">)}]":
            depth -= 1
        if ch == "," and depth == 0:
            parts.append("".join(cur).strip())
            cur = []
        else:
            cur.append(ch)
    if cur or parts:
        parts.append("".join(cur).strip())
    return [p for p in parts if p != ""] if not s.strip() else parts


def find_balanced_parens(line: str, start_idx: int):
    depth = 0
    for i in range(start_idx, len(line)):
        ch = line[i]
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 0:
                return i
    return -1


def parse_param_addrspaces(ir: str):
    res = {}
    for line in ir.splitlines():
        if line.startswith("define ") and "@" in line:
            at = line.find("@")
            lp = line.find("(", at)
            if lp < 0:
                continue
            rp = find_balanced_parens(line, lp)
            if rp < 0:
                continue
            params = split_top_level(line[lp + 1 : rp])
            for idx, p in enumerate(params):
                am = re.search(r"addrspace\((\d+)\)", p)
                if am:
                    res[idx] = int(am.group(1))
            break
    return res


def upgrade_sample_texture_line(line: str):
    if "@air.sample_texture_" not in line:
        return line, 0
    at = line.find("@air.sample_texture_")
    lp = line.find("(", at)
    if lp < 0:
        return line, 0
    rp = find_balanced_parens(line, lp)
    if rp < 0:
        return line, 0
    args = split_top_level(line[lp + 1 : rp])
    is_decl = line.lstrip().startswith("declare ")
    if len(args) == 7:
        if is_decl:
            new_args = args + ["float", "i32"]
        else:
            new_args = args + ["float 0.000000e+00", "i32 0"]
    elif len(args) == 8:
        if is_decl:
            new_args = args[:-1] + ["float", args[-1]]
        else:
            new_args = args[:-1] + ["float 0.000000e+00", args[-1]]
    else:
        return line, 0
    new_line = line[: lp + 1] + ", ".join(new_args) + line[rp:]
    return new_line, 1


def rewrite_ir(ir: str):
    changed = 0
    samplers = {}

    def repl_itp(m):
        val = int(m.group(1))
        if val not in samplers:
            samplers[val] = f"@__air_sampler_state_{len(samplers)}"
        return samplers[val]

    new_ir, n_itp = ITP_RE.subn(repl_itp, ir)
    if n_itp > 0:
        decls = [f"{name} = internal addrspace(2) constant i64 {val}, align 8" for val, name in samplers.items()]
        block = "\n" + "\n".join(decls) + "\n"
        idx = new_ir.find("\ndefine ")
        assert idx >= 0, "no define found in IR"
        new_ir = new_ir[:idx] + block + new_ir[idx:]
        changed += n_itp

    param_as = parse_param_addrspaces(new_ir)

    def repl_buf(m):
        nonlocal changed
        prefix, pidx_s, rest = m.group(1), m.group(2), m.group(3)
        if '"air.address_space"' in rest:
            return m.group(0)
        aspace = param_as.get(int(pidx_s), 2)
        changed += 1
        return f'{prefix} !"air.address_space", i32 {aspace},{rest}'

    new_ir = BUF_MD_RE.sub(repl_buf, new_ir)

    out_lines = []
    for line in new_ir.splitlines(keepends=True):
        upd, n = upgrade_sample_texture_line(line)
        changed += n
        out_lines.append(upd)
    return "".join(out_lines), changed


def patch_metallib_bytes(b: bytes):
    assert b[:4] == b"MTLB"
    funcs_off, _ = struct.unpack_from("<QQ", b, 0x18)
    bc_off, bc_len = struct.unpack_from("<QQ", b, 0x48)
    p = funcs_off + 4
    count = struct.unpack_from("<I", b, funcs_off)[0]
    entries = []
    for _ in range(count):
        sz = struct.unpack_from("<I", b, p)[0]
        rec = bytearray(b[p : p + sz])
        q, info = 4, {"rec": rec, "hash_pos": None, "offt_pos": None, "mdsz_pos": None, "name": "", "offt": (0, 0, 0)}
        while q < sz:
            tag = bytes(rec[q : q + 4])
            if tag == b"ENDT":
                break
            ln = struct.unpack_from("<H", rec, q + 4)[0]
            val = bytes(rec[q + 6 : q + 6 + ln])
            if tag == b"NAME":
                info["name"] = val.rstrip(b"\0").decode("utf-8", "replace")
            elif tag == b"HASH":
                info["hash_pos"] = q + 6
            elif tag == b"OFFT":
                info["offt_pos"] = q + 6
                info["offt"] = struct.unpack("<QQQ", val)
            elif tag == b"MDSZ" and ln == 8:
                info["mdsz_pos"] = q + 6
            q += 6 + ln
        entries.append(info)
        p += sz

    new_bc = bytearray()
    patched_funcs = 0
    for i, e in enumerate(entries):
        rel = e["offt"][2]
        nxt = entries[i + 1]["offt"][2] if i + 1 < len(entries) else bc_len
        orig_chunk = b[bc_off + rel : bc_off + nxt]
        hdr_off, raw_sz = struct.unpack_from("<II", orig_chunk, 8)
        raw_bc = orig_chunk[hdr_off : hdr_off + raw_sz]
        ir = subprocess.run(["llvm-dis-19", "-o", "-"], input=raw_bc, check=True, capture_output=True).stdout.decode("utf-8")
        new_ir, n = rewrite_ir(ir)
        if n > 0:
            re_bc = subprocess.run(["llvm-as-19", "-o", "-"], input=new_ir.encode("utf-8"), check=True, capture_output=True).stdout
            # Verify re-disassembly cleanly
            subprocess.run(["llvm-dis-19", "-o", "/dev/null"], input=re_bc, check=True)
            if re_bc[:4] == b"\xde\xc0\x17\x0b":
                chunk = re_bc
            else:
                wrapper = bytearray(orig_chunk[:hdr_off])
                struct.pack_into("<I", wrapper, 12, len(re_bc))
                chunk = bytes(wrapper) + re_bc
            if len(chunk) % 16:
                chunk += b"\x00" * (16 - (len(chunk) % 16))
            patched_funcs += 1
        else:
            chunk = orig_chunk
        new_rel = len(new_bc)
        new_bc.extend(chunk)
        e["new_hash"] = hashlib.sha256(chunk).digest()
        e["new_offt"] = (e["offt"][0], e["offt"][1], new_rel)
        e["new_mdsz"] = len(chunk)

    out = bytearray(b[:bc_off])
    out.extend(new_bc)
    struct.pack_into("<Q", out, 0x10, len(out))
    struct.pack_into("<Q", out, 0x50, len(new_bc))
    p = funcs_off + 4
    for e in entries:
        out[p + e["hash_pos"] : p + e["hash_pos"] + 32] = e["new_hash"]
        struct.pack_into("<QQQ", out, p + e["offt_pos"], *e["new_offt"])
        if e["mdsz_pos"] is not None:
            struct.pack_into("<Q", out, p + e["mdsz_pos"], e["new_mdsz"])
        p += len(e["rec"])
    return bytes(out), patched_funcs, [e["name"] for e in entries]


def main():
    if OUT_ROOT.exists():
        shutil.rmtree(OUT_ROOT)
    OUT_ROOT.mkdir(parents=True, exist_ok=True)
    total_bytes = 0
    written = 0
    with zipfile.ZipFile(IPA_PATH) as zf:
        for n in sorted(zf.namelist()):
            if not n.endswith(".metallib") or "Payload/Aweme.app/" not in n:
                continue
            rel = n.split("Payload/Aweme.app/", 1)[1]
            orig = zf.read(n)
            patched, pcnt, fnames = patch_metallib_bytes(orig)
            if pcnt == 0:
                print(f"SKIP clean: {rel} ({len(orig)} B, {len(fnames)} funcs)")
                continue
            dst = OUT_ROOT / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes(patched)
            total_bytes += len(patched)
            written += 1
            sample_fn = fnames[0] if fnames else ""
            print(f"PATCHED {rel:65s} {pcnt:3d}/{len(fnames):3d} funcs {len(orig):7d}->{len(patched):7d} B (fn0={sample_fn})")
            if rel == "trn_processor.metallib":
                TRN_FW_PATH.write_bytes(patched)
    print(f"Done: wrote {written} patched .metallib files ({total_bytes / 1024 / 1024:.2f} MB) under {OUT_ROOT}")


if __name__ == "__main__":
    main()
