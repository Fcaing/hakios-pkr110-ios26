#!/usr/bin/env bash
set -euo pipefail

XNU="/root/k90-port/xnu26-pkr110"
for d in CodeSignature CoreEntitlements TrustCache; do
    cp -rn "/root/hakios/include/external/$d" "$XNU/EXTERNAL_HEADERS/"
done

python3 - << 'PY'
for p in (
    "/root/k90-port/xnu26-pkr110/libkern/libkern/c++/OSData.h",
    "/root/k90-port/xnu26-pkr110/BUILD/obj/EXPORT_HDRS/libkern/libkern/c++/OSData.h",
):
    try:
        s = open(p).read()
    except FileNotFoundError:
        continue
    old = "static_assert(KALLOC_TYPE_IS_DATA_ONLY(T) || (acquisition == kValueNoCopy),"
    new = "static_assert(XNU_NO_TYPE_BUILTINS || KALLOC_TYPE_IS_DATA_ONLY(T) || (acquisition == kValueNoCopy),"
    if old in s:
        open(p, "w").write(s.replace(old, new, 1))
        print("Patched", p)
PY

exec bash /root/k90-port/scripts/build_xnu26_wsl.sh
