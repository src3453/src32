---
name: cc-wax-cache-and-jit-rebuild
description: Why cc.wax rebuilt every time and why toggling --features jit recompiles cpt32
metadata:
  type: project
---

- `foundation/lib/cc/build.py:build_command` bypassed the artifact cache (`run=`), and the cache also refused to
  store cc.wax because `tools/chibicc/preprocess.c` contains the text `__DATE__`/`__TIME__` (it implements them).
  Fix: `build_command(..., run=)` and `ArtifactCache.run(..., timestamp_sources=[...])` exempting that file.
  **Why:** the token scan is a heuristic; exempt only sources that merely implement the macros.
- cargo recompiles the `cpt32` bin whenever the feature set changes (bin fingerprint is shared across feature sets;
  deps stay cached). `foundation/run.py` always built without features, so alternating with `--features jit` rebuilt
  every time. `run.py --jit` now builds with `--features jit` and sets `cpu.microarchitecture: jit`.
  **How to apply:** always build with the same features in a working session.
- `build_sdk` (host chibicc over libc units) is still re-run each build; not cached.
