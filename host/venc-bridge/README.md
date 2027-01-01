<!-- SPDX-License-Identifier: LicenseRef-MITNC-1.0 -->
# u2604 venc-bridge — T86 hardware video encode bridge

Userspace bridge between container VA-API clients (`ffmpeg` `h264_vaapi` /
`hevc_vaapi`, OBS `ffmpeg_vaapi`) and the XRING O1 Codec2 hardware encoders
`c2.xring.avc.encoder` / `c2.xring.hevc.encoder`.

## Files

| File | Purpose |
|---|---|
| [`u2604_venc_proto.h`](u2604_venc_proto.h) | Framed `AF_UNIX` `SOCK_STREAM` wire protocol (`VENC_PROTO_VERSION=1`), `SCM_RIGHTS` fd attachment, static asserts |
| [`u2604-vencd.cpp`](u2604-vencd.cpp) | Host daemon: `SO_PEERCRED` allowlist, default `--isolate 1` fork+exec worker per session, Android API 35 `AMediaCodec` backend, host deterministic Annex-B mock backend |
| [`u2604-venc-client.cpp`](u2604-venc-client.cpp) | Standalone NV12 client / verifier (fd-attached memfd or inline fallback, Annex-B NAL validation, self-contained IDR check, fd-leak accounting) |
| [`build.sh`](build.sh) | Host x86_64 mock + Android API 35 ARM64 daemon + Linux ARM64 client build with warning/leak/metadata checks |
| [`test-venc-bridge.sh`](test-venc-bridge.sh) | End-to-end host suite: isolation, AVC/HEVC flows, FORCE_IDR, inline/fd, raw protocol errors, max-sessions busy, `SO_PEERCRED`, fd baseline, SIGTERM worker cleanup, home-path scan |
| [`test_venc_raw.py`](test_venc_raw.py) | Raw protocol helper used by the shell suite |

## Protocol

- Request messages: `VENC_MSG_OPEN`, `VENC_MSG_ENCODE_FRAME`, `VENC_MSG_FLUSH`,
  `VENC_MSG_CLOSE`.
- Reply messages: `VENC_MSG_OK` (OPEN/FRAME/FLUSH/CLOSE ack payload),
  `VENC_MSG_BITSTREAM`, `VENC_MSG_EOS`, `VENC_MSG_ERROR`.
- `VENC_MSG_ENCODE_FRAME` carries either one NV12 DMA-BUF/memfd fd via
  `SCM_RIGHTS` (`inline_size=0`) or inline NV12 bytes in the same message.
- Codec parameter sets (`BUFFER_FLAG_CODEC_CONFIG` SPS/PPS or VPS/SPS/PPS) are
  cached and prepended to every IDR/IRAP that lacks them; every keyframe
  `VENC_MSG_BITSTREAM` is self-contained for `ffmpeg`/OBS.

## Socket paths

- Container side (VA-API driver default): `/opt/mb-sock/venc.sock`
- Host side (Android daemon default):
  `/data/adb/u2604-mali-host/mb-sock/venc.sock`
- Override on the daemon with `--sock PATH` / `--socket PATH` or
  `U2604_VENC_SOCK`; override in the VA-API driver and client with
  `U2604_VENC_SOCK`.
- Driver kill-switch: `U2604_VAAPI_ENABLE_ENC=0` hides `VAEntrypointEncSlice`.
- Driver CPU-copy fallback: `U2604_VENC_INLINE=1` sends inline NV12 instead of
  a DMA-BUF fd.

## Build and test

```bash
# Host mock daemon + host client + Android API 35 daemon + Linux ARM64 client
BUILD_DIR=/tmp/venc-build bash host/venc-bridge/build.sh

# Host integration suite (240 checks)
BUILD_DIR=/tmp/venc-build bash host/venc-bridge/test-venc-bridge.sh

# ASan/UBSan host-only build and suite
SANITIZE=1 HOST_ONLY=1 BUILD_DIR=/tmp/venc-asan bash host/venc-bridge/build.sh
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
  BUILD_DIR=/tmp/venc-asan bash host/venc-bridge/test-venc-bridge.sh
```

## Android backend notes (Stage 2 live validation)

- Uses `AMediaCodec_createCodecByName("c2.xring.avc.encoder")` /
  `"c2.xring.hevc.encoder"` with fallback `AMediaCodec_createEncoderByType`.
- Configures `color-format=21` (`COLOR_FormatYUV420SemiPlanar`) with fallback
  `0x7f420888` (`COLOR_FormatYUV420Flexible`), `bitrate-mode`
  (`CBR=2`, `VBR=1`, `CQ/CQP=0`), `frame-rate`, `i-frame-interval`, `stride`,
  `slice-height`, `max-b-frames=0`, and mapped profile/level constants.
- **Android 17 Codec2 CQ/CQP quirk (live-verified)**: CCodec rejects
  `bitrate-mode=0` configure with `media_status=-10000` unless the MediaFormat
  `"quality"` key is present. `"video-qp-average"` maps to the output
  `coded.average-qp` and `video-qp-*` keys have no C2 equivalents on the
  XRING O1 encoders; the vendor encoder converts `quality` (0..100) to
  QP = `51 - floor(quality/2)` (measured on live `c2.xring.avc.encoder`; the
  same vendor quality path drives `c2.xring.hevc.encoder`). The daemon maps
  the requested VA-API QP to `quality = clamp(2*(51 - qp), 0, 100)` so
  `-qp 24` produces actual QP 24 and `-qp 40` produces QP 40 (real CQP
  bitstreams verified with decode-back PSNR).
- Reads the encoder input format after `start()` and copies NV12 respecting the
  codec-reported stride/slice-height.
- `FORCE_IDR` uses `AMediaCodec_setParameters` with the AOSP `"request-sync"`
  key; flush queues an empty `AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM` input
  buffer and drains until the output EOS flag.
- Hardware minimum dimensions are enforced as 144x144 (2x2 aligned) on Android;
  the host mock accepts 16x16 for small tests.
- Live validation 2027-01-02 (Android 17 / XRING O1): `FORCE_IDR`
  (`"request-sync"`) produces IDR frames at the exact requested frame indices
  (H.264 & HEVC: frames 0, 11, 22 with `--force-idr-every 11`), and CQP via
  `-rc_mode CQP -qp 24`/`40` works for `h264_vaapi` and `hevc_vaapi` with
  valid bitstreams, `ffprobe` High/Main 1280x720 profiles, and high
  decode-back PSNR.
