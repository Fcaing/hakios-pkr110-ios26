set -euo pipefail
H=/mnt/c/Users/Administrator/Documents/deepseek-harness/default-workspace/hakios-pkr110-handoff
REL=/root/k90-port/release-v026/hackios-k90-v0.2.6
IPSW=/root/k90-port/ipsw-v57
FW="$H/phone/fw-pkr110"
OUT="$H/out/rebuilt-20261130"

python3 - "$REL" "$IPSW" "$FW" "$OUT/root-pkr110.apfs" << 'PYEOF'
import json, os, plistlib, shutil, subprocess, sys, tempfile
from pathlib import Path

rel = Path(sys.argv[1])
ipsw = Path(sys.argv[2])
fw_dir = Path(sys.argv[3])
out_apfs = Path(sys.argv[4])

sys.path.insert(0, str(rel / "tools/release"))
import localfiles
from localfiles import file_sha256 as digest

manifest = json.loads((rel / "manifest.json").read_text())
recipes_doc = plistlib.loads((rel / "local-files.plist").read_bytes())
recipes = recipes_doc["files"]
seven = shutil.which("7z") or shutil.which("7zz")
assert seven, "7z not found"

# Check which firmware recipes exist
fw_recipes = [r for r in recipes if r["kind"] == "firmware"]
print(f"Total recipes: {len(recipes)}, firmware recipes: {len(fw_recipes)}")
for r in fw_recipes:
    print(f"  fw recipe: path={r['path']} source={r['source']} name={r['name']}")

fw = {}
for r in fw_recipes:
    src = r["source"]
    if src == "zap":
        fw[r["name"]] = (fw_dir / "gen80000_zap.mbn").read_bytes()
        print(f"  -> injected Ace 5 Pro gen80000_zap.mbn ({len(fw[r['name']])} B)")
    elif src == "iris":
        fw[r["name"]] = (fw_dir / "vpu35_4v.mbn").read_bytes()
        print(f"  -> injected Ace 5 Pro vpu35_4v.mbn ({len(fw[r['name']])} B)")
    else:
        # Skip K90-specific modem/bt/camera firmware for Ace 5 Pro bring-up (we won't enable wifi/bt/cam yet)
        fw[r["name"]] = None
        print(f"  -> skipping K90-only {src}:{r['name']} for Ace 5 Pro initial bring-up")

DMGS = ("os", "systemos", "appos")
with tempfile.TemporaryDirectory(prefix="pkr110-root-") as tmp:
    work = Path(tmp)
    print("Extracting required iOS 26.6.2 files from local DMGs with 7z...")
    refs = {r["from"] for r in recipes if "from" in r}
    ios = {}
    for vol in DMGS:
        paths = sorted({ref.split(":", 1)[1] for ref in refs if ref.startswith(vol + ":")})
        if not paths:
            continue
        lst = work / f"{vol}.list"
        lst.write_text("".join(p + "\n" for p in paths))
        ext = work / vol
        subprocess.run([seven, "x", "-y", "-bso0", "-bsp0", str(ipsw / f"{vol}.dmg"), f"-o{ext}", f"@{lst}"], check=True)
        for p in paths:
            assert (ext / p).is_file(), f"Missing {vol}:{p}"
            ios[f"{vol}:{p}"] = ext / p
    print(f"Extracted {len(ios)} iOS 26.6.2 files.")

    print("Generating /private/var skeleton from os.dmg...")
    listing = work / "var.slt"
    with open(listing, "w") as f:
        subprocess.run([seven, "l", "-slt", str(ipsw / "os.dmg"), "private/var/*"], stdout=f, stderr=subprocess.DEVNULL, check=True)
    skeleton = subprocess.run([sys.executable, str(rel / "hackios-xnu-userland/ios26/full-system.py"), "skeleton", str(listing)], capture_output=True, text=True, check=True).stdout

    print("Staging root tree...")
    staging = work / "root"
    staging.mkdir()
    by_path = {r["path"]: r for r in recipes}
    entries = manifest["root"]["entries"]
    skipped_paths = {r["path"] for r in fw_recipes if fw[r["name"]] is None}

    for relp, kind, mode, target in entries:
        if relp in skipped_paths:
            continue
        dest = staging / relp
        if kind == "dir":
            dest.mkdir(exist_ok=True)
        elif kind == "link":
            os.symlink(target, dest)
        elif relp not in by_path:
            shutil.copyfile(rel / "root" / relp, dest)

    jobs_dir = staging / "LaunchDaemons"
    active_recipes = [r for r in recipes if r["path"] not in skipped_paths]
    order = sorted(active_recipes, key=lambda r: r["kind"] == "cache")
    for r in order:
        jobs = {p.name: p.read_bytes() for p in jobs_dir.glob("*.plist")} if r["kind"] == "cache" else {}
        data = localfiles.make(r, lambda ref: ios[ref].read_bytes(), skeleton, jobs, lambda name: fw[name])
        (staging / r["path"]).write_bytes(data)

    for relp, kind, mode, _ in reversed(entries):
        if relp in skipped_paths:
            continue
        if kind != "link":
            os.chmod(staging / relp, mode)

    print(f"Packing {out_apfs} ...")
    subprocess.run([
        sys.executable, str(rel / "hackios-xnu-userland/tools/apfs/mkapfs.py"),
        "-z", "--plain", "fw", "-o", str(out_apfs),
        f"{manifest['volume']}={staging}"
    ], check=True)

print(f"SUCCESS: {out_apfs} ({out_apfs.stat().st_size} B, sha256={digest(out_apfs)})")
PYEOF
ls -lh "$OUT/root-pkr110.apfs"