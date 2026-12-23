#!/usr/bin/env python3
"""High-speed multi-threaded AEA1 decryptor, IM4P extractor, 7z progress runner, and copy helper.

Subcommands:
  decrypt      Zero-copy ZIP_STORED reader + multi-threaded AEA1 decryption (AES-256-CTR + HMAC + LZFSE + SHA-256)
  extract-im4p Extract payload from an ASN.1 DER IM4P directly inside an IPSW (with optional LZFSE decode)
  run-7z       Execute 7z with -mmt=on -bsp1 and emit throttled [PROGRESS] lines while preserving full log
  copy-file    Stream-copy a file in 8 MiB chunks with throttled [PROGRESS] speed/ETA reporting

Progress protocol (stdout, unbuffered):
  [PROGRESS] <0-100> | <concise Chinese status>
"""
import argparse
import base64
import concurrent.futures
import ctypes
import ctypes.util
import hashlib
import hmac
import json
import os
import re
import struct
import subprocess
import sys
import time
import urllib.request
import zipfile

_CRYPTO_CACHE = None


def _get_crypto():
    global _CRYPTO_CACHE
    if _CRYPTO_CACHE is not None:
        return _CRYPTO_CACHE
    try:
        from cryptography.hazmat.primitives import hashes, hmac as crypto_hmac, serialization
        from cryptography.hazmat.primitives.asymmetric import ec
        from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
        from cryptography.hazmat.primitives.ciphers.aead import AESGCM
        from cryptography.hazmat.primitives.kdf.hkdf import HKDF, HKDFExpand
    except ImportError:
        check(False, "缺少 python3-cryptography（请安装: sudo apt install python3-cryptography）")
    _CRYPTO_CACHE = (hashes, crypto_hmac, serialization, ec, Cipher, algorithms, modes, AESGCM, HKDF, HKDFExpand)
    return _CRYPTO_CACHE

PROFILE_SYMMETRIC = 1
LZFSE = ord("e")
CHECKSUM_BYTES = {0: 0, 2: 32}


def emit_progress(pct, msg):
    p = max(0, min(100, int(round(pct))))
    sys.stdout.write(f"[PROGRESS] {p} | {msg}\n")
    sys.stdout.flush()


def map_pct(p_start, p_end, frac):
    frac = max(0.0, min(1.0, frac))
    return p_start + (p_end - p_start) * frac


def check(ok, what):
    if not ok:
        raise SystemExit(f"fast_aea_decrypt.py: ERROR: {what}")


def _hpke_extract(salt, ikm):
    hashes, crypto_hmac = _get_crypto()[:2]
    h = crypto_hmac.HMAC(salt or b"\0" * 32, hashes.SHA256())
    h.update(ikm)
    return h.finalize()


def _hpke_expand(prk, info, length):
    hashes, crypto_hmac = _get_crypto()[:2]
    out, t, i = b"", b"", 1
    while len(out) < length:
        h = crypto_hmac.HMAC(prk, hashes.SHA256())
        h.update(t + info + bytes([i]))
        t = h.finalize()
        out += t
        i += 1
    return out[:length]


def _hpke_labeled_extract(suite, salt, label, ikm):
    return _hpke_extract(salt, b"HPKE-v1" + suite + label + ikm)


def _hpke_labeled_expand(suite, prk, label, info, length):
    return _hpke_expand(prk, length.to_bytes(2, "big") + b"HPKE-v1" + suite + label + info, length)


def fetch_aea_key_from_auth(auth):
    m_url = re.search(rb"https://wkms-public\.apple\.com/fcs-keys/[A-Za-z0-9_+/-]+=*", auth)
    check(m_url is not None, "AEA auth data missing Apple WKMS fcs-key-url")
    m_resp = re.search(rb'\{"enc-request"[^}]*\}', auth)
    check(m_resp is not None, "AEA auth data missing fcs-response JSON")
    url = m_url.group().decode()
    response = json.loads(m_resp.group())

    last_err = None
    pem = None
    for attempt in range(3):
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "fast-aea-decrypt/1.0"})
            pem = urllib.request.urlopen(req, timeout=30).read()
            break
        except Exception as e:
            last_err = e
            time.sleep(1.0 * (attempt + 1))
    check(pem is not None, f"无法从 wkms-public.apple.com 获取公钥: {last_err}")

    _, _, serialization, ec, _, _, _, AESGCM, _, _ = _get_crypto()
    sk = serialization.load_pem_private_key(pem, None)
    enc = base64.b64decode(response["enc-request"])
    ct = base64.b64decode(response["wrapped-key"])

    kem_suite = b"KEM" + (0x10).to_bytes(2, "big")
    pk_e = ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(), enc)
    dh = sk.exchange(ec.ECDH(), pk_e)
    pk_rm = sk.public_key().public_bytes(
        serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint
    )
    eae_prk = _hpke_labeled_extract(kem_suite, b"", b"eae_prk", dh)
    shared = _hpke_labeled_expand(kem_suite, eae_prk, b"shared_secret", enc + pk_rm, 32)
    suite = b"HPKE" + (0x10).to_bytes(2, "big") + (1).to_bytes(2, "big") + (2).to_bytes(2, "big")
    context = (
        b"\0"
        + _hpke_labeled_extract(suite, b"", b"psk_id_hash", b"")
        + _hpke_labeled_extract(suite, b"", b"info_hash", b"")
    )
    secret = _hpke_labeled_extract(suite, shared, b"secret", b"")
    key = _hpke_labeled_expand(suite, secret, b"key", context, 32)
    nonce = _hpke_labeled_expand(suite, secret, b"base_nonce", context, 12)
    return AESGCM(key).decrypt(nonce, ct, b"")


def _hkdf(key, info, length=80, salt=None):
    hashes, _, _, _, _, _, _, _, HKDF, _ = _get_crypto()
    return HKDF(hashes.SHA256(), length, salt, info).derive(key)


def _header_key(material):
    return material[:32], material[32:64], material[64:80]


def _ctr_decrypt(key, iv, data):
    _, _, _, _, Cipher, algorithms, modes, _, _, _ = _get_crypto()
    decryptor = Cipher(algorithms.AES(key), modes.CTR(iv)).decryptor()
    return decryptor.update(data) + decryptor.finalize()


def _aea_mac(key, data, prefix=b""):
    h = hmac.new(key, prefix, hashlib.sha256)
    h.update(data)
    h.update(struct.pack("<Q", len(prefix)))
    return h.digest()


def _load_lzfse_fn():
    args = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p]
    path = ctypes.util.find_library("compression")
    if path:
        fn = ctypes.CDLL(path).compression_decode_buffer
        fn.argtypes = args + [ctypes.c_int]
        fn.restype = ctypes.c_size_t
        extra = (0x801,)
    else:
        lib = None
        cands = []
        found = ctypes.util.find_library("lzfse")
        if found:
            cands.append(found)
        cands.extend([
            "liblzfse.so.1",
            "liblzfse.so",
            "/lib/x86_64-linux-gnu/liblzfse.so.1",
            "/usr/lib/x86_64-linux-gnu/liblzfse.so.1",
        ])
        for cand in cands:
            try:
                lib = ctypes.CDLL(cand)
                break
            except OSError:
                continue
        check(lib is not None, "缺少 LZFSE 解压库（请安装: sudo apt install liblzfse1）")
        fn = lib.lzfse_decode_buffer
        fn.argtypes = args
        fn.restype = ctypes.c_size_t
        extra = ()
    return fn, extra


def _decode_lzfse(fn, extra, data, size):
    dst = ctypes.create_string_buffer(size + 1)
    n = fn(dst, size + 1, data, len(data), None, *extra)
    check(n == size, f"LZFSE 解压长度不匹配: 实际 {n}, 预期 {size}")
    return dst.raw[:size]


class _BoundedFile:
    """Zero-copy slice view over an open binary file (for ZIP_STORED members inside IPSW)."""

    def __init__(self, fobj, start, size):
        self._f = fobj
        self._end = start + size
        self._pos = start
        self.size = size
        self._f.seek(start)

    def read(self, n=-1):
        rem = self._end - self._pos
        if rem <= 0:
            return b""
        if n < 0 or n > rem:
            n = rem
        data = self._f.read(n)
        self._pos += len(data)
        return data

    def close(self):
        self._f.close()


def _open_aea_source(ipsw_path, member_name, input_path):
    """Return (stream, total_size, zero_copy_bool, cleanup_fn)."""
    if input_path:
        f = open(input_path, "rb", buffering=8 << 20)
        sz = os.fstat(f.fileno()).st_size
        return f, sz, True, f.close

    zf = zipfile.ZipFile(ipsw_path, "r")
    zi = zf.getinfo(member_name)
    if zi.compress_type == zipfile.ZIP_STORED:
        raw_f = open(ipsw_path, "rb", buffering=8 << 20)
        raw_f.seek(zi.header_offset)
        lh = raw_f.read(30)
        sig, _, _, _, _, _, _, _, _, fn_len, ex_len = struct.unpack("<4sHHHHHIIIHH", lh)
        check(sig == b"PK\x03\x04", f"ZIP 本地头签名异常: {member_name}")
        data_off = zi.header_offset + 30 + fn_len + ex_len
        zf.close()
        bf = _BoundedFile(raw_f, data_off, zi.file_size)
        return bf, zi.file_size, True, bf.close

    stream = zf.open(zi, "r")

    def _close():
        stream.close()
        zf.close()

    return stream, zi.file_size, False, _close


def _read_exact(stream, n):
    if n == 0:
        return b""
    buf = stream.read(n)
    if len(buf) == n:
        return buf
    chunks = [buf]
    got = len(buf)
    while got < n:
        c = stream.read(n - got)
        if not c:
            break
        chunks.append(c)
        got += len(c)
    check(got == n, f"AEA 数据流提前结束: 实际 {got}, 预期 {n}")
    return b"".join(chunks)


def cmd_decrypt(args):
    t0 = time.monotonic()
    label = args.label or (os.path.basename(args.member or args.input))
    p_start, p_end = args.progress_start, args.progress_end
    threads = args.threads or min(os.cpu_count() or 8, 16)

    emit_progress(p_start, f"{label}: 正在打开 AEA 数据源（{'直读零拷贝' if args.ipsw else '文件'}）...")
    stream, size, zero_copy, cleanup = _open_aea_source(args.ipsw, args.member, args.input)
    try:
        hdr12 = _read_exact(stream, 12)
        magic, profile_scrypt, auth_size = struct.unpack("<4sII", hdr12)
        check(magic == b"AEA1", f"不是有效的 AEA1 文件: {magic!r}")
        check(
            (profile_scrypt & 0xFFFFFF) == PROFILE_SYMMETRIC,
            f"不支持的 AEA profile: {profile_scrypt & 0xFFFFFF}",
        )
        auth = _read_exact(stream, auth_size)
        salt = _read_exact(stream, 32)
        root_mac = _read_exact(stream, 32)
        root_data = _read_exact(stream, 48)
        cluster_mac = _read_exact(stream, 32)

        emit_progress(p_start, f"{label}: 正在向 Apple 公钥接口获取解密密钥...")
        if args.key_base64:
            key = base64.b64decode(args.key_base64)
        else:
            key = fetch_aea_key_from_auth(auth)

        main_key = _hkdf(key, b"AEA_AMK" + struct.pack("<I", profile_scrypt), len(key), salt)
        rh_mac, rh_key, rh_iv = _header_key(_hkdf(main_key, b"AEA_RHEK"))
        h = hmac.new(
            rh_mac,
            cluster_mac + auth + root_data + struct.pack("<Q", 32 + auth_size),
            hashlib.sha256,
        )
        check(hmac.compare_digest(root_mac, h.digest()), "AEA 根头 HMAC 校验失败（密钥不匹配）")

        file_size, encrypted_size, segment_size, per_cluster, compression, checksum = struct.unpack(
            "<QQIIBB", _ctr_decrypt(rh_key, rh_iv, root_data)[:26]
        )
        check(encrypted_size == size, f"AEA 长度不符: 实际 {size}, 声明 {encrypted_size}")
        check(
            checksum in CHECKSUM_BYTES and 0 < segment_size <= (256 << 20) and 0 < per_cluster <= (256 << 10),
            "不支持的 AEA 根头参数",
        )

        lzfse_fn, lzfse_extra = (None, ())
        if compression == LZFSE:
            lzfse_fn, lzfse_extra = _load_lzfse_fn()
        entry_sz = 8 + CHECKSUM_BYTES[checksum]
        total_mb = file_size / (1024.0 * 1024.0)
        mode_tag = f"{threads} 线程" + (" · 零拷贝直读" if zero_copy else "")
        emit_progress(
            p_start,
            f"{label}: 开始解密 ({total_mb:.0f} MB, {mode_tag})",
        )

        os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
        written = 0
        cluster = 0
        last_emit = 0.0
        t_dec = time.monotonic()

        hashes, _, _, _, _, _, _, _, _, HKDFExpand = _get_crypto()

        def process_segment(task):
            prk_c, index, plain_size, stored_size, data, want_hash, expected_mac = task
            s_mac, s_key, s_iv = _header_key(
                HKDFExpand(hashes.SHA256(), 80, b"AEA_SK" + struct.pack("<I", index)).derive(prk_c)
            )
            check(
                hmac.compare_digest(expected_mac, _aea_mac(s_mac, data)),
                f"cluster {cluster} segment {index} HMAC 校验失败",
            )
            plain = _ctr_decrypt(s_key, s_iv, data)
            if stored_size != plain_size:
                check(lzfse_fn is not None, f"不支持的压缩格式: {chr(compression)!r}")
                plain = _decode_lzfse(lzfse_fn, lzfse_extra, plain, plain_size)
            if checksum == 2:
                check(
                    hashlib.sha256(plain).digest() == want_hash,
                    f"cluster {cluster} segment {index} SHA-256 校验失败",
                )
            return plain

        with open(args.output, "wb", buffering=8 << 20) as out:
            with concurrent.futures.ThreadPoolExecutor(max_workers=threads) as pool:
                while written < file_size:
                    ck = _hkdf(main_key, b"AEA_CK" + struct.pack("<I", cluster), 32)
                    ch_mac, ch_key, ch_iv = _header_key(_hkdf(ck, b"AEA_CHEK"))
                    headers = _read_exact(stream, entry_sz * per_cluster)
                    macs = _read_exact(stream, 32 + 32 * per_cluster)
                    check(
                        hmac.compare_digest(cluster_mac, _aea_mac(ch_mac, headers, macs)),
                        f"cluster {cluster} HMAC 校验失败",
                    )
                    cluster_mac = macs[:32]
                    headers = _ctr_decrypt(ch_key, ch_iv, headers)
                    prk_c = hmac.new(b"\0" * 32, ck, hashlib.sha256).digest()

                    tasks = []
                    planned = written
                    for index in range(per_cluster):
                        plain_size, stored_size = struct.unpack_from("<II", headers, index * entry_sz)
                        expected = min(segment_size, file_size - planned)
                        check(
                            plain_size == expected,
                            f"cluster {cluster} segment {index}: size {plain_size} != expected {expected}",
                        )
                        if expected == 0:
                            check(stored_size == 0, f"cluster {cluster} segment {index} 非空")
                            continue
                        seg_data = _read_exact(stream, stored_size)
                        want_hash = headers[index * entry_sz + 8 : (index + 1) * entry_sz]
                        exp_mac = macs[32 + 32 * index : 64 + 32 * index]
                        tasks.append((prk_c, index, plain_size, stored_size, seg_data, want_hash, exp_mac))
                        planned += plain_size

                    # Submit all segments in this cluster concurrently and write in strict order.
                    futures = [pool.submit(process_segment, t) for t in tasks]
                    for fut in futures:
                        plain = fut.result()
                        out.write(plain)
                        written += len(plain)
                        now = time.monotonic()
                        if now - last_emit >= 0.35 or written >= file_size:
                            elapsed = max(now - t_dec, 0.001)
                            done_mb = written / (1024.0 * 1024.0)
                            speed = done_mb / elapsed
                            frac = written / float(file_size) if file_size else 1.0
                            eta = (file_size - written) / max(written / elapsed, 1.0)
                            emit_progress(
                                map_pct(p_start, p_end, frac),
                                f"{label}: {done_mb:.0f}/{total_mb:.0f} MB ({speed:.1f} MB/s, 剩余 {eta:.0f}s)",
                            )
                            last_emit = now
                    cluster += 1

        pad_mac = _header_key(_hkdf(main_key, b"AEA_PAK"))[0]
        ph = hmac.new(pad_mac, b"", hashlib.sha256)
        while True:
            chunk = stream.read(1 << 20)
            if not chunk:
                break
            ph.update(chunk)
        check(hmac.compare_digest(cluster_mac, ph.digest()), "AEA 尾部填充 HMAC 校验失败")

        total_elapsed = max(time.monotonic() - t0, 0.001)
        avg_speed = total_mb / total_elapsed
        emit_progress(
            p_end,
            f"{label}: 解密完成 {total_mb:.0f} MB（用时 {total_elapsed:.1f}s，均速 {avg_speed:.1f} MB/s）",
        )
    finally:
        cleanup()


def _der_read_tlv(buf, pos):
    tag = buf[pos]
    pos += 1
    length = buf[pos]
    pos += 1
    if length & 0x80:
        nb = length & 0x7F
        length = int.from_bytes(buf[pos : pos + nb], "big")
        pos += nb
    return tag, buf[pos : pos + length], pos + length


def cmd_extract_im4p(args):
    with zipfile.ZipFile(args.ipsw, "r") as zf:
        raw = zf.read(args.member)
    tag, seq_body, _ = _der_read_tlv(raw, 0)
    check(tag == 0x30, f"IM4P 外层不是 ASN.1 SEQUENCE (tag=0x{tag:02x})")
    pos = 0
    t0, magic, pos = _der_read_tlv(seq_body, pos)
    check(t0 == 0x16 and magic == b"IM4P", f"不是有效的 IM4P 结构: {magic!r}")
    _t1, _fourcc, pos = _der_read_tlv(seq_body, pos)
    _t2, _desc, pos = _der_read_tlv(seq_body, pos)
    t3, payload, pos = _der_read_tlv(seq_body, pos)
    check(t3 == 0x04, f"IM4P 载荷不是 OCTET STRING (tag=0x{t3:02x})")

    # If the payload is LZFSE-compressed (bvx2 / bvxn / bvx-), decompress using liblzfse.
    if payload[:4] in (b"bvx2", b"bvxn", b"bvx-", b"bvx1"):
        fn, extra = _load_lzfse_fn()
        cap = max(len(payload) * 8, 1 << 20)
        for _ in range(6):
            dst = ctypes.create_string_buffer(cap)
            n = fn(dst, cap, payload, len(payload), None, *extra)
            if 0 < n < cap:
                payload = dst.raw[:n]
                break
            cap *= 2
        else:
            check(False, "IM4P LZFSE 解压缓冲区不足")

    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    with open(args.output, "wb") as out:
        out.write(payload)
    print(f"  已提取 IM4P 载荷 -> {args.output} ({len(payload)} 字节)")


def cmd_run_7z(args):
    label = args.label or os.path.basename(args.archive)
    p_start, p_end = args.progress_start, args.progress_end
    os.makedirs(args.out, exist_ok=True)
    os.makedirs(os.path.dirname(os.path.abspath(args.log)), exist_ok=True)
    cmd = ["7z", "x", "-y", "-snl", "-mmt=on", "-bsp1", args.archive, f"-o{args.out}"]
    t0 = time.monotonic()
    emit_progress(p_start, f"{label}: 正在启动 7z 多线程解包...")
    pct_re = re.compile(r"^\s*(\d{1,3})%")
    last_emit = 0.0
    last_pct = -1

    with open(args.log, "wb") as logf:
        proc = subprocess.Popen(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            bufsize=0,
        )
        buf = bytearray()
        while True:
            chunk = proc.stdout.read(4096)
            if not chunk:
                break
            buf.extend(chunk)
            while True:
                idx_r = buf.find(b"\r")
                idx_n = buf.find(b"\n")
                if idx_r < 0 and idx_n < 0:
                    break
                if idx_r >= 0 and (idx_n < 0 or idx_r < idx_n):
                    sep = idx_r
                    skip = 2 if (idx_r + 1 < len(buf) and buf[idx_r + 1 : idx_r + 2] == b"\n") else 1
                else:
                    sep = idx_n
                    skip = 1
                line_b = bytes(buf[:sep])
                del buf[: sep + skip]
                raw_text = line_b.decode("utf-8", errors="replace")
                # 7-Zip -bsp1 uses \x08 backspaces to erase progress text before final status lines
                # such as "Everything is Ok" or "ERROR: ...". Emit progress from pre-\x08 segments
                # and apply backspaces so final status/error lines are never swallowed from logf.
                if "\x08" in raw_text:
                    for part in raw_text.split("\x08"):
                        pm = pct_re.match(part.strip())
                        if pm:
                            sub = min(100, int(pm.group(1)))
                            now = time.monotonic()
                            if sub != last_pct and (now - last_emit >= 0.35 or sub == 100):
                                elapsed = now - t0
                                emit_progress(
                                    map_pct(p_start, p_end, sub / 100.0),
                                    f"{label}: 7z 解包 {sub}%（已耗时 {elapsed:.0f}s）",
                                )
                                last_emit = now
                                last_pct = sub
                    chars = []
                    cur = 0
                    for ch in raw_text:
                        if ch == "\x08":
                            if cur > 0:
                                cur -= 1
                        else:
                            if cur < len(chars):
                                chars[cur] = ch
                            else:
                                chars.append(ch)
                            cur += 1
                    text = "".join(chars).strip()
                    if not text:
                        continue
                    m = pct_re.match(text)
                    if m and not re.search(r"[A-Za-z]", text[m.end():]):
                        sub = min(100, int(m.group(1)))
                        now = time.monotonic()
                        if sub != last_pct and (now - last_emit >= 0.35 or sub == 100):
                            elapsed = now - t0
                            emit_progress(
                                map_pct(p_start, p_end, sub / 100.0),
                                f"{label}: 7z 解包 {sub}%（已耗时 {elapsed:.0f}s）",
                            )
                            last_emit = now
                            last_pct = sub
                        continue
                    logf.write((text + "\n").encode("utf-8"))
                    continue
                text = raw_text.strip()
                if not text:
                    continue
                m = pct_re.match(text)
                if m and not re.search(r"[A-Za-z]", text[m.end():]):
                    sub = min(100, int(m.group(1)))
                    now = time.monotonic()
                    if sub != last_pct and (now - last_emit >= 0.35 or sub == 100):
                        elapsed = now - t0
                        emit_progress(
                            map_pct(p_start, p_end, sub / 100.0),
                            f"{label}: 7z 解包 {sub}%（已耗时 {elapsed:.0f}s）",
                        )
                        last_emit = now
                        last_pct = sub
                    continue
                logf.write(line_b + b"\n")
        if buf:
            text = bytes(buf).decode("utf-8", errors="replace").strip()
            if text and not pct_re.match(text):
                logf.write(bytes(buf) + b"\n")
        rc = proc.wait()

    elapsed = time.monotonic() - t0
    emit_progress(p_end, f"{label}: 7z 解包结束（用时 {elapsed:.1f}s，退出码 {rc}）")
    sys.exit(rc)


def cmd_copy_file(args):
    src, dst = args.src, args.dst
    label = args.label or os.path.basename(dst)
    p_start, p_end = args.progress_start, args.progress_end
    total = os.path.getsize(src)
    total_mb = total / (1024.0 * 1024.0)
    os.makedirs(os.path.dirname(os.path.abspath(dst)), exist_ok=True)
    done = 0
    t0 = time.monotonic()
    last_emit = 0.0
    emit_progress(p_start, f"{label}: 开始导出 ({total_mb:.1f} MB)")
    with open(src, "rb", buffering=8 << 20) as fin, open(dst, "wb", buffering=8 << 20) as fout:
        while True:
            chunk = fin.read(8 << 20)
            if not chunk:
                break
            fout.write(chunk)
            done += len(chunk)
            now = time.monotonic()
            if now - last_emit >= 0.3 or done >= total:
                elapsed = max(now - t0, 0.001)
                done_mb = done / (1024.0 * 1024.0)
                speed = done_mb / elapsed
                frac = done / float(total) if total else 1.0
                emit_progress(
                    map_pct(p_start, p_end, frac),
                    f"{label}: {done_mb:.1f}/{total_mb:.1f} MB ({speed:.1f} MB/s)",
                )
                last_emit = now
    elapsed = max(time.monotonic() - t0, 0.001)
    emit_progress(p_end, f"{label}: 导出完成 {total_mb:.1f} MB（用时 {elapsed:.1f}s）")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_dec = sub.add_parser("decrypt")
    src = p_dec.add_mutually_exclusive_group(required=True)
    src.add_argument("--ipsw", help="IPSW ZIP path (zero-copy for ZIP_STORED members)")
    src.add_argument("--input", help="Standalone .aea file path")
    p_dec.add_argument("--member", help="ZIP member path inside --ipsw")
    p_dec.add_argument("-o", "--output", required=True)
    p_dec.add_argument("--key-base64", default="")
    p_dec.add_argument("--threads", type=int, default=0)
    p_dec.add_argument("--progress-start", type=float, default=0.0)
    p_dec.add_argument("--progress-end", type=float, default=100.0)
    p_dec.add_argument("--label", default="")

    p_im4p = sub.add_parser("extract-im4p")
    p_im4p.add_argument("--ipsw", required=True)
    p_im4p.add_argument("--member", required=True)
    p_im4p.add_argument("-o", "--output", required=True)

    p_7z = sub.add_parser("run-7z")
    p_7z.add_argument("--archive", required=True)
    p_7z.add_argument("--out", required=True)
    p_7z.add_argument("--log", required=True)
    p_7z.add_argument("--progress-start", type=float, default=0.0)
    p_7z.add_argument("--progress-end", type=float, default=100.0)
    p_7z.add_argument("--label", default="")

    p_cp = sub.add_parser("copy-file")
    p_cp.add_argument("src")
    p_cp.add_argument("dst")
    p_cp.add_argument("--progress-start", type=float, default=0.0)
    p_cp.add_argument("--progress-end", type=float, default=100.0)
    p_cp.add_argument("--label", default="")

    args = ap.parse_args()
    if args.cmd == "decrypt":
        if args.ipsw and not args.member:
            ap.error("--ipsw requires --member")
        cmd_decrypt(args)
    elif args.cmd == "extract-im4p":
        cmd_extract_im4p(args)
    elif args.cmd == "run-7z":
        cmd_run_7z(args)
    elif args.cmd == "copy-file":
        cmd_copy_file(args)


if __name__ == "__main__":
    main()
