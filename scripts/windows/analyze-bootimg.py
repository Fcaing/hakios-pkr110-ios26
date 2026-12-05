#!/usr/bin/env python3
"""只读分析 boot.img 头 + 内核段结构。用来对比"能启动的 2.9MB"和"Load Error 的 9.4MB"。"""
import gzip, io, os, struct, sys

def parse(path):
    b = open(path, 'rb').read()
    print("=" * 78)
    print(f"{path}  ({len(b)} B = 0x{len(b):X})")
    magic = b[:8]
    print(f"  magic            {magic!r}")
    if magic != b'ANDROID!':
        print("  不是 Android boot image，跳过")
        return
    kernel_size, kernel_addr, ramdisk_size, ramdisk_addr = struct.unpack_from('<4I', b, 8)
    second_size, second_addr, tags_addr, page_size = struct.unpack_from('<4I', b, 24)
    os_version, name = struct.unpack_from('<II', b, 40)
    mkbootargs = b[48:48+512].split(b'\0')[0]
    header_size = struct.unpack_from('<I', b, 1644)[0]
    header_version = struct.unpack_from('<I', b, 1648)[0]
    cmdline = b[568:568+1536].split(b'\0')[0]
    signature_size = struct.unpack_from('<I', b, 1584)[0]
    print(f"  kernel      size=0x{kernel_size:X} ({kernel_size})  addr=0x{kernel_addr:X}")
    print(f"  ramdisk     size=0x{ramdisk_size:X} ({ramdisk_size})  addr=0x{ramdisk_addr:X}")
    print(f"  second      size=0x{second_size:X}  addr=0x{second_addr:X}")
    print(f"  tags_addr   0x{tags_addr:X}   page_size={page_size}  os_version=0x{os_version:X} ({os_version})")
    print(f"  header_size={header_size}  header_version={header_version}  signature_size={signature_size}")
    print(f"  product     {name!r}   mkbootargs={mkbootargs!r}")
    print(f"  cmdline     {cmdline!r}")

    # 段布局：v4 = 头(4096) + 内核 N 页 + 引导区(4096) + 签名(4096)
    kpages = (kernel_size + page_size - 1) // page_size
    k_off = page_size
    r_off = k_off + kpages * page_size
    print(f"  --- 布局 ---")
    print(f"  header      [0x0000, 0x{page_size:X})")
    print(f"  kernel      [0x{k_off:X}, 0x{k_off+kernel_size:X})   占 {kpages} 页")
    print(f"  ramdisk     [0x{r_off:X}, 0x{r_off+ramdisk_size:X})")
    end_rd = r_off + ((ramdisk_size + page_size - 1)//page_size)*page_size
    print(f"  boot_sign   [0x{end_rd:X}, 0x{end_rd+page_size:X})")
    print(f"  recovery_sig[0x{end_rd+page_size:X}, 0x{end_rd+2*page_size:X})   (signature_size={signature_size})")
    print(f"  文件总长    0x{len(b):X}   段计算值 0x{end_rd+2*page_size:X}   差 {len(b)-(end_rd+2*page_size)}")

    # 内核段内容
    k = b[k_off:k_off+kernel_size]
    print(f"  --- 内核段前 16 字节 --- {k[:16].hex()}")
    # 开头是 BootShim 机器码（ARM64），找 gzip 魔数
    for i in range(0, min(len(k), 0x400)):
        if k[i:i+2] == b'\x1f\x8b':
            try:
                d = gzip.decompress(k[i:])
                print(f"  gzip @ kernel+0x{i:X} -> 解压 {len(d)} B (0x{len(d):X})")
            except Exception as e:
                print(f"  gzip @ kernel+0x{i:X} 解压失败: {e}")
            break
    else:
        print("  内核段里没找到 gzip 魔数")

    # 找 XNUP 容器
    idx = k.find(b'XNUP')
    if idx >= 0:
        sz = struct.unpack_from('<I', k, idx+4)[0] if idx + 8 <= len(k) else 0
        print(f"  XNUP @ kernel+0x{idx:X}   next dword=0x{sz:X} ({sz})")
    else:
        print("  内核段里没有 XNUP")
    print(f"  内核段尾部 16 字节: {k[-16:].hex()}")

for p in sys.argv[1:]:
    try:
        parse(p)
    except Exception as e:
        print(f"{p}: {e}")
