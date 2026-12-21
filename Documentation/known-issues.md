# Known Issues & Limitations

This repository concludes active bringup on `pkr110` at Stage 58i. The following issues remain intentionally unfixed and are documented transparently for anyone continuing this work:

## 1. Landscape Control Center Liquid Glass Refraction (90° Transpose)
- **Symptom:** In landscape orientation, all Liquid Glass / `CABackdropLayer` controls inside Control Center (and the AirPlay dark box) sample a transposed backdrop region.
- **Verified Root Cause:** Captured live landscape CC frames (`u, v`) and confirmed mathematically (`err = 0.067`) that backdrop controls sample **`L(v, 1 - u)`** (a 90° coordinate transpose between the rotated render target and the portrait-backed `IOSurface`).
- **Status:** Experimental `portraitView` (`surfTex`) substitution hooks exist in `userland/metal_compat.m` (`rot-enc hooks`), but the full UV/backdrop coordinate fix in the compositor/Metal shim is incomplete.

## 2. Game Movement Jitter (e.g., `czrxd`)
- **Symptom:** Despite **98.6% GMEM**, `mean=2.30 ms`, `max=15 ms`, and zero GPU faults/resets, some games (`czrxd`) still exhibit character movement jitter during gameplay.
- **Notes:** Appears unrelated to raw GPU frame time or GMEM residency; likely tied to input/display pacing, frame presentation timing, or game-engine vsync/delta-time interaction on the rotated/scaled display pipeline.

## 3. Portrait ↔ Landscape Launch Transition Stutter
- **Symptom:** Launching a landscape game from portrait Home Screen shows a laggy/unnatural rotation transition animation.
- **Notes:** Driven by the software/GPU rotation copy path and surface re-allocation overhead in `metal_compat.m` during simultaneous orientation change and first-frame bringup.

## 4. Unsupported Features
- Face ID, NFC reader, Dual-SIM (DSDS active dual-data), Siri / Apple Intelligence, USB data/iTunes sync while iOS is running (Dual-CDC debug only).
