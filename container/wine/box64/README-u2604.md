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
