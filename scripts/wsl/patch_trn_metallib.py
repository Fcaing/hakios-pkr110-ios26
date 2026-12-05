#!/usr/bin/env python3
import hashlib
import re
import struct
import subprocess
from pathlib import Path

IN_PATH = Path('/root/k90-port/trn_processor.metallib')
OUT_PATH = Path('/root/k90-port/root-m4-staging/fw/trn_processor_air2.metallib')

ITP_RE = re.compile(r'inttoptr\s*\(\s*i64\s+(-?\d+)\s+to\s+ptr\s+addrspace\(2\)\s*\)')
BUF_MD_RE = re.compile(r'(!\d+\s*=\s*!\{i32\s+(\d+),\s*!"air\.buffer",)(.*?\})')

def parse_param_addrspaces(ir: str):
    m = re.search(r'^define\s+[^@]*@[^\s(]+\(([^)]*)\)', ir, re.M)
    if not m:
        return {}
    params_str = m.group(1)
    # Split top-level comma-separated parameters (respecting <> and {})
    parts, cur, depth = [], [], 0
    for ch in params_str:
        if ch in '<({[': depth += 1
        elif ch in '>)}]': depth -= 1
        if ch == ',' and depth == 0:
            parts.append(''.join(cur).strip())
            cur = []
        else:
            cur.append(ch)
    if cur:
        parts.append(''.join(cur).strip())
    res = {}
    for idx, p in enumerate(parts):
        am = re.search(r'addrspace\((\d+)\)', p)
        if am:
            res[idx] = int(am.group(1))
    return res

def rewrite_ir(ir: str):
    changed = 0
    # 1. Rewrite inline AIR 1.6 inttoptr constexpr samplers to @__air_sampler_state_N globals
    samplers = {}
    def repl_itp(m):
        val = int(m.group(1))
        if val not in samplers:
            samplers[val] = f'@__air_sampler_state_{len(samplers)}'
        return samplers[val]
    new_ir, n_itp = ITP_RE.subn(repl_itp, ir)
    if n_itp > 0:
        decls = [f'{name} = internal addrspace(2) constant i64 {val}, align 8'
                 for val, name in samplers.items()]
        block = '\n' + '\n'.join(decls) + '\n'
        idx = new_ir.find('\ndefine ')
        assert idx >= 0, 'no define found in IR'
        new_ir = new_ir[:idx] + block + new_ir[idx:]
        changed += n_itp

    # 2. Add explicit !"air.address_space", i32 <as> to any !"air.buffer" metadata lacking it
    param_as = parse_param_addrspaces(new_ir)
    def repl_buf(m):
        nonlocal changed
        prefix, pidx_s, rest = m.group(1), m.group(2), m.group(3)
        if '"air.address_space"' in rest:
            return m.group(0)
        pidx = int(pidx_s)
        aspace = param_as.get(pidx, 2)
        changed += 1
        return f'{prefix} !"air.address_space", i32 {aspace},{rest}'
    new_ir = BUF_MD_RE.sub(repl_buf, new_ir)

    # 3. Upgrade 7-arg air.sample_texture_2d.v4f32 (omits min_lod, flags) to 9-arg AIR 2.x
    decl_pat = 'declare <4 x float> @air.sample_texture_2d.v4f32(ptr addrspace(1) nocapture readonly, ptr addrspace(2) nocapture readonly, <2 x float>, i1, <2 x i32>, i1, float)'
    decl_rep = 'declare <4 x float> @air.sample_texture_2d.v4f32(ptr addrspace(1) nocapture readonly, ptr addrspace(2) nocapture readonly, <2 x float>, i1, <2 x i32>, i1, float, float, i32)'
    if decl_pat in new_ir:
        new_ir = new_ir.replace(decl_pat, decl_rep)
        changed += 1

    call_re = re.compile(r'(@air\.sample_texture_2d\.v4f32\()(.*?)(\)\s*(?:#\d+)?)$')
    out_lines = []
    for line in new_ir.splitlines(keepends=True):
        if '@air.sample_texture_2d.v4f32(' in line and not line.lstrip().startswith('declare '):
            m = call_re.search(line.rstrip('\r\n'))
            if m:
                args_str = m.group(2)
                depth = 0
                commas = 0
                for ch in args_str:
                    if ch in '<({[':
                        depth += 1
                    elif ch in '>)}]':
                        depth -= 1
                    elif ch == ',' and depth == 0:
                        commas += 1
                if commas == 6:
                    eol = line[len(line.rstrip('\r\n')):]
                    line = line[:m.start(2)] + args_str + ', float 0.000000e+00, i32 0' + m.group(3) + eol
                    changed += 1
        out_lines.append(line)
    new_ir = ''.join(out_lines)
    return new_ir, changed

def main():
    b = IN_PATH.read_bytes()
    assert b[:4] == b'MTLB'
    funcs_off, funcs_len = struct.unpack_from('<QQ', b, 0x18)
    bc_off, bc_len = struct.unpack_from('<QQ', b, 0x48)

    p = funcs_off + 4
    count = struct.unpack_from('<I', b, funcs_off)[0]
    entries = []
    for _ in range(count):
        sz = struct.unpack_from('<I', b, p)[0]
        rec = bytearray(b[p:p + sz])
        q, end = 4, sz
        info = {'rec': rec, 'hash_pos': None, 'offt_pos': None, 'name': '', 'offt': (0, 0, 0)}
        while q < end:
            tag = bytes(rec[q:q + 4])
            if tag == b'ENDT': break
            ln = struct.unpack_from('<H', rec, q + 4)[0]
            val = bytes(rec[q + 6:q + 6 + ln])
            if tag == b'NAME': info['name'] = val.rstrip(b'\0').decode('utf-8', 'replace')
            elif tag == b'HASH': info['hash_pos'] = q + 6
            elif tag == b'OFFT':
                info['offt_pos'] = q + 6
                info['offt'] = struct.unpack('<QQQ', val)
            q += 6 + ln
        entries.append(info)
        p += sz

    new_bc = bytearray()
    patched = 0
    for i, e in enumerate(entries):
        rel = e['offt'][2]
        nxt = entries[i + 1]['offt'][2] if i + 1 < len(entries) else bc_len
        orig_chunk = b[bc_off + rel : bc_off + nxt]
        hdr_off, raw_sz = struct.unpack_from('<II', orig_chunk, 8)
        raw_bc = orig_chunk[hdr_off : hdr_off + raw_sz]
        ir = subprocess.run(['llvm-dis-19', '-o', '-'], input=raw_bc,
                            check=True, capture_output=True).stdout.decode('utf-8')
        new_ir, n = rewrite_ir(ir)
        if n > 0:
            re_bc = subprocess.run(['llvm-as-19', '-o', '-'], input=new_ir.encode('utf-8'),
                                   check=True, capture_output=True).stdout
            if re_bc[:4] == b'\xde\xc0\x17\x0b':
                chunk = re_bc
            else:
                wrapper = bytearray(orig_chunk[:hdr_off])
                struct.pack_into('<I', wrapper, 12, len(re_bc))
                chunk = bytes(wrapper) + re_bc
            if len(chunk) % 16:
                chunk += b'\x00' * (16 - (len(chunk) % 16))
            patched += 1
        else:
            chunk = orig_chunk
        new_rel = len(new_bc)
        new_bc.extend(chunk)
        e['new_hash'] = hashlib.sha256(chunk).digest()
        e['new_offt'] = (e['offt'][0], e['offt'][1], new_rel)

    out = bytearray(b[:bc_off])
    out.extend(new_bc)
    struct.pack_into('<Q', out, 0x10, len(out))
    struct.pack_into('<Q', out, 0x50, len(new_bc))
    p = funcs_off + 4
    for e in entries:
        out[p + e['hash_pos'] : p + e['hash_pos'] + 32] = e['new_hash']
        struct.pack_into('<QQQ', out, p + e['offt_pos'], *e['new_offt'])
        p += len(e['rec'])

    OUT_PATH.write_bytes(out)
    print(f'Patched {patched}/{len(entries)} functions -> {OUT_PATH} ({len(out)} bytes)')

if __name__ == '__main__':
    main()
