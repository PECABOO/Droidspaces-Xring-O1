# u2604-box64-next-exp (isolated box64 experimental prefix)

Cross-compiled on PC for Ubuntu 26.04 arm64 (glibc 2.43), from official
`ptitSeb/box64` main HEAD `c1e220fd638b630c13f9090e04fbf54bd8b76ac4`
(64 commits after the T12-tested `b1a16674c2717e300e09dc3f96ae12d2f954ea54`).
Build flags match T12: `ARM64=ON ARM_DYNAREC=ON BAD_SIGNAL=ON RelWithDebInfo`,
with ISA baseline `armv8.2-a+crc+crypto+fp16+rcpc+dotprod -mtune=cortex-a76`.

## Install on device (isolated prefix only)

```bash
sudo tar --zstd -xpf u2604-box64-next-exp.tar.zst -C /
bash verify-box64-next-ondevice.sh
```

The tarball extracts only into `/opt/u2604-box64-next-exp/`. It does not write
`/etc/binfmt.d`, `/proc/sys/fs/binfmt_misc`, `/usr/bin/box64`, or
`/opt/u2604-box64-exp/`.

## Explicit use (no binfmt registration)

```bash
/opt/u2604-box64-next-exp/bin/box64 --version
/opt/u2604-box64-next-exp/bin/box64 <path-to-x86_64-elf> [args...]
PATH=/opt/u2604-box64-next-exp/bin:$PATH box64 wine ...   # experiment shell only
```

Optional guest-library path for a session:

```bash
export BOX64_LD_LIBRARY_PATH=/opt/u2604-box64-next-exp/lib/box64-x86_64-linux-gnu
```

## Guardrails

1. Never install the reference-only `docs/reference-only-do-not-install/binfmt.d/*`
   files and never register a binfmt_misc entry for this prefix unless that is a
   separate, explicit, reversible decision.
2. Do not modify `/usr/bin/box64`, `/usr/local/bin/box64`, or
   `/opt/u2604-box64-exp/`; this package is self-contained under its own prefix.
3. Requires Ubuntu 26.04 arm64 / glibc >= 2.43 (binary embeds GLIBC_2.43 symbols).
4. `bin/box64-bash` is an x86_64 guest ELF helper; keep it in the package if the
   on-device smoke test uses it.

## Rollback

```bash
sudo rm -rf /opt/u2604-box64-next-exp
```

## `wine64-box` GPU stack & Dynarec profiles

`container/wine/bin/wine64-box` defaults to the PanVK kbase stack in
`/opt/u2604-panvk` (`panfrost_icd.aarch64.json`, symlink to
`share/vulkan/icd.d/panfrost_icd.aarch64.json`, and `/opt/u2604-panvk/lib`),
keeps Vulkan/DXVK on PanVK Vulkan 1.4, and routes OpenGL (`winex11`/`wined3d`
GL) to Native Panfrost GL 4.6 from the same unified prefix
(`GALLIUM_DRIVER=panfrost`, `MESA_LOADER_DRIVER_OVERRIDE=panfrost`,
`PANFROST_KBASE_GL_DEFAULT=panfrost`),
enables `DXVK_STATE_CACHE=1` (cached under
`${XDG_CACHE_HOME:-$HOME/.cache}/dxvk-state-cache`) and
`MESA_SHADER_CACHE_MAX_SIZE=2G`, and prefers
`/opt/u2604-box64-exp/bin/box64` (override with `U2604_BOX64_BIN` or
`BOX64_BIN`).

Select a Dynarec profile with `U2604_BOX64_PROFILE` (`balanced` [default],
`perf`, `compat`, or `raw`). Every variable uses `${VAR:-default}` so explicit
caller overrides always win:

| Variable | `compat` | `balanced` (default) | `perf` |
|---|---:|---:|---:|
| `BOX64_SSE42` | `1` | `1` | `1` |
| `BOX64_DYNAREC_STRONGMEM` | `1` | `1` | `0` |
| `BOX64_DYNAREC_BIGBLOCK` | `1` | `2` | `3` |
| `BOX64_DYNAREC_CALLRET` | `0` | `1` | `1` |
| `BOX64_DYNAREC_FORWARD` | `128` | `512` | `1024` |
| `BOX64_DYNAREC_SAFEFLAGS` | `2` | `1` | `0` |
| `BOX64_DYNAREC_NATIVEFLAGS` | `0` | `1` | `1` |
| `BOX64_DYNAREC_FASTNAN` | `0` | `1` | `1` |
| `BOX64_DYNAREC_FASTROUND` | `0` | `1` | `1` |
| `BOX64_DYNAREC_WAIT` | `1` | `1` | `1` |
| `BOX64_DYNAREC_ALIGNED_ATOMICS` | `0` | `0` | `1` |

### Verification notes (Box64 arm64 v0.4.5 `e273803649`, VA39)

- All variables above were confirmed present in `/opt/u2604-box64-exp/bin/box64`.
- `BOX64_SSE41` is **not** present in v0.4.5 (`BOX64_SSE42` is used instead).
- `BOX64_MMAP32` is intentionally left unset for 64-bit guests on 39-bit VA
  (`VA_BITS=39`) so large Wine/DXVK heaps are not forced below 4 GB.

### Headless CPU-only A/B benchmark (XRING O1, `nice -n 19`, 3 trials)

Pure-C static x86_64 loop (6M iterations of non-inlined hash/branch/FP mix) run
under `/opt/u2604-box64-exp/bin/box64` (`hash=0xf8884e0f947d2d7e`,
`fp=585041.824784` identical across all runs):

- `legacy` (`BOX64_DYNAREC=1 BOX64_SSE41=1`): 24.87 / 26.22 / 25.09 ms (avg 25.39 ms)
- `compat`: 37.64 / 32.11 / 38.00 ms (avg 35.92 ms)
- `balanced`: 24.53 / 28.79 / 25.58 ms (avg 26.30 ms)
- `perf`: 22.10 / 22.52 / 23.08 ms (avg 22.57 ms, ~11.1% faster than legacy)
