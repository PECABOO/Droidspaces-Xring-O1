#!/usr/bin/env python3
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
"""Raw protocol tests for the T86 u2604-vencd encode bridge."""

import argparse
import array
import os
import socket
import struct
import sys
import time

MAGIC = 0x434E4556
VERSION = 1

MSG_OPEN = 1
MSG_ENCODE_FRAME = 2
MSG_FLUSH = 3
MSG_CLOSE = 4
MSG_OK = 5
MSG_BITSTREAM = 6
MSG_EOS = 7
MSG_ERROR = 8

CODEC_AVC = 1
CODEC_HEVC = 2
RC_CQP = 1
RC_CBR = 2
RC_VBR = 3

OK_OPEN = 1
OK_FRAME = 2
OK_FLUSH = 3
OK_CLOSE = 4

FRAME_FLAG_FORCE_IDR = 1
BS_FLAG_KEYFRAME = 1
BS_FLAG_CONFIG = 2

ERR_BAD_REQUEST = 1
ERR_UNAUTHORIZED = 2
ERR_UNSUPPORTED = 4
ERR_TOO_LARGE = 6
ERR_BUSY = 7
ERR_NOT_OPEN = 10
ERR_PROTOCOL = 11

MAX_PAYLOAD = 112 * 1024 * 1024
hdr_struct = struct.Struct("<IHHII")
open_struct = struct.Struct("<12I")
ok_struct = struct.Struct("<2IQ6I")
frame_struct = struct.Struct("<Q6IQ2I")
bs_struct = struct.Struct("<Q2I")
err_struct = struct.Struct("<2I120s")


class Checker:
    def __init__(self):
        self.passed = 0
        self.failed = 0

    def check(self, cond, label):
        if cond:
            self.passed += 1
            print("PASS: " + label)
        else:
            self.failed += 1
            print("FAIL: " + label, file=sys.stderr)


def pack_hdr(mtype, payload_len, flags=0):
    return hdr_struct.pack(MAGIC, VERSION, mtype, payload_len, flags)


def send_msg(sock, mtype, payload=b"", fd=None, flags=0):
    hdr = pack_hdr(mtype, len(payload), flags)
    if fd is None:
        sock.sendall(hdr)
    else:
        sent = 0
        while sent < len(hdr):
            n = sock.sendmsg(
                [hdr[sent:]],
                [(socket.SOL_SOCKET, socket.SCM_RIGHTS, struct.pack("i", fd))],
            )
            if n <= 0:
                raise OSError("sendmsg returned 0")
            sent += n
    if payload:
        sock.sendall(payload)


def recv_exact(sock, n):
    data = bytearray()
    fds = []
    first = True
    while len(data) < n:
        if first:
            rdata, anc, _flags, _addr = sock.recvmsg(
                n - len(data), socket.CMSG_SPACE(4 * 4)
            )
            first = False
            for level, ctype, cdata in anc:
                if level == socket.SOL_SOCKET and ctype == socket.SCM_RIGHTS:
                    fa = array.array("i")
                    fa.frombytes(cdata[: len(cdata) - (len(cdata) % fa.itemsize)])
                    fds.extend(fa.tolist())
        else:
            rdata = sock.recv(n - len(data))
            if not rdata:
                break
        if not rdata:
            break
        data.extend(rdata)
    return bytes(data), fds


def recv_msg(sock):
    hdr_bytes, fds = recv_exact(sock, 16)
    fd = fds[0] if fds else -1
    for extra in fds[1:]:
        os.close(extra)
    if len(hdr_bytes) != 16:
        return None, b"", fd
    magic, version, mtype, plen, _flags = hdr_struct.unpack(hdr_bytes)
    if magic != MAGIC or version != VERSION:
        return ("BAD", mtype, plen), b"", fd
    if plen > MAX_PAYLOAD:
        return ("TOO_LARGE", mtype, plen), b"", fd
    payload = b""
    if plen:
        # payload carries no ancillary data in this protocol; plain recv is fine
        chunks = []
        got = 0
        while got < plen:
            chunk = sock.recv(min(65536, plen - got))
            if not chunk:
                break
            chunks.append(chunk)
            got += len(chunk)
        payload = b"".join(chunks)
    return mtype, payload, fd


def parse_ok(payload):
    if len(payload) < ok_struct.size:
        return None
    return ok_struct.unpack(payload[: ok_struct.size])


def parse_bs(payload):
    if len(payload) < bs_struct.size:
        return None, b""
    pts, flags, _res = bs_struct.unpack(payload[: bs_struct.size])
    return (pts, flags), payload[bs_struct.size :]


def parse_err(payload):
    if len(payload) < err_struct.size:
        if len(payload) >= 8:
            code, _res = struct.unpack("<2I", payload[:8])
            return code, ""
        return -1, ""
    code, _res, msg = err_struct.unpack(payload[: err_struct.size])
    return code, msg.split(b"\0", 1)[0].decode("ascii", "replace")


def send_open(
    sock,
    codec=CODEC_AVC,
    width=320,
    height=240,
    fps_num=30,
    fps_den=1,
    bitrate=4000000,
    rc=RC_VBR,
    qp=26,
    gop=60,
    profile=100,
    level=41,
):
    payload = open_struct.pack(
        codec, width, height, fps_num, fps_den, bitrate, rc, qp, gop, profile, level, 0
    )
    send_msg(sock, MSG_OPEN, payload)


def send_frame(
    sock,
    pts,
    width,
    height,
    data,
    flags=0,
    y_stride=None,
    uv_stride=None,
    uv_offset=None,
    use_fd=False,
    fd_size_override=None,
    inline_size_override=None,
):
    y_stride = width if y_stride is None else y_stride
    uv_stride = width if uv_stride is None else uv_stride
    uv_offset = width * height if uv_offset is None else uv_offset
    fd = None
    if use_fd:
        memfd = os.memfd_create("venc-raw-frame", os.MFD_CLOEXEC)
        os.ftruncate(memfd, len(data))
        os.pwrite(memfd, data, 0)
        fd = memfd
        fd_size = len(data) if fd_size_override is None else fd_size_override
        inline_size = 0 if inline_size_override is None else inline_size_override
        payload = frame_struct.pack(
            pts,
            width,
            height,
            y_stride,
            uv_stride,
            uv_offset,
            flags,
            fd_size,
            inline_size,
            0,
        )
        try:
            send_msg(sock, MSG_ENCODE_FRAME, payload, fd=fd)
        finally:
            os.close(fd)
    else:
        inline_size = len(data) if inline_size_override is None else inline_size_override
        payload = frame_struct.pack(
            pts,
            width,
            height,
            y_stride,
            uv_stride,
            uv_offset,
            flags,
            0,
            inline_size,
            0,
        )
        send_msg(sock, MSG_ENCODE_FRAME, payload + data)


def make_nv12(width, height, seed=0):
    y_size = width * height
    uv_rows = (height + 1) // 2
    out = bytearray(y_size + width * uv_rows)
    for i in range(len(out)):
        out[i] = (i * 7 + seed * 31 + 0x20) & 0xFF
    return bytes(out)


def connect(path, timeout=10.0):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(timeout)
    s.connect(path)
    return s


def open_session(sock, **kwargs):
    send_open(sock, **kwargs)
    mtype, payload, fd = recv_msg(sock)
    if fd >= 0:
        os.close(fd)
    if mtype != MSG_OK:
        raise AssertionError("expected OPEN OK, got %r" % (mtype,))
    ok = parse_ok(payload)
    if ok is None or ok[0] != OK_OPEN:
        raise AssertionError("bad OPEN OK payload")
    return ok


def recv_until_ack(sock, expected_ack, expected_pts=None):
    bitstreams = []
    acks = []
    while True:
        mtype, payload, fd = recv_msg(sock)
        if fd >= 0:
            os.close(fd)
            raise AssertionError("unexpected fd on reply")
        if mtype == MSG_BITSTREAM:
            bitstreams.append(parse_bs(payload))
        elif mtype == MSG_OK:
            ok = parse_ok(payload)
            if ok is None:
                raise AssertionError("short OK")
            if ok[0] == expected_ack:
                if expected_ack == OK_FRAME and expected_pts is not None:
                    if ok[2] != expected_pts:
                        raise AssertionError("FRAME ack pts mismatch")
                return ok, bitstreams
            acks.append(ok)
        elif mtype == MSG_EOS:
            if expected_ack in (OK_FLUSH, OK_CLOSE):
                continue
            raise AssertionError("unexpected EOS")
        elif mtype == MSG_ERROR:
            code, msg = parse_err(payload)
            return ("ERROR", code, msg), bitstreams
        else:
            raise AssertionError("unexpected message %r" % (mtype,))


def split_nals(data, codec):
    scs = []
    i = 0
    n = len(data)
    while i + 3 <= n:
        if data[i] == 0 and data[i + 1] == 0 and data[i + 2] == 1:
            four = i > 0 and data[i - 1] == 0
            scs.append((i - 1 if four else i, i + 3))
            i += 3
        else:
            i += 1
    out = []
    for k, (_start, nstart) in enumerate(scs):
        nend = scs[k + 1][0] if k + 1 < len(scs) else n
        if nend <= nstart:
            continue
        nal = data[nstart:nend]
        if not nal:
            continue
        if codec == CODEC_AVC:
            t = nal[0] & 0x1F
        else:
            if len(nal) < 2:
                t = 0
            else:
                t = (nal[0] >> 1) & 0x3F
        out.append((t, nal))
    return out


def has_required_ps(codec, nals):
    types = {t for t, _ in nals}
    if codec == CODEC_AVC:
        return 7 in types and 8 in types
    return {32, 33, 34}.issubset(types)


def has_vcl(codec, nals):
    for t, _ in nals:
        if codec == CODEC_AVC:
            if 1 <= t <= 5:
                return True
        else:
            if t <= 31:
                return True
    return False


def has_key_slice(codec, nals):
    for t, _ in nals:
        if codec == CODEC_AVC:
            if t == 5:
                return True
        else:
            if 16 <= t <= 21:
                return True
    return False


def do_flush_and_close(sock, checks, label):
    send_msg(sock, MSG_FLUSH)
    bss = []
    flush_ok = False
    eos = False
    for _ in range(10):
        mtype, payload, fd = recv_msg(sock)
        if fd >= 0:
            os.close(fd)
            checks.check(False, label + ": unexpected fd on FLUSH")
            return
        if mtype == MSG_BITSTREAM:
            bss.append(parse_bs(payload))
        elif mtype == MSG_OK:
            ok = parse_ok(payload)
            if ok and ok[0] == OK_FLUSH:
                flush_ok = True
            elif ok and ok[0] == OK_FRAME:
                pass
        elif mtype == MSG_EOS:
            eos = True
            break
        elif mtype == MSG_ERROR:
            checks.check(False, label + ": FLUSH ERROR %r" % (parse_err(payload),))
            return
        else:
            checks.check(False, label + ": unexpected FLUSH reply %r" % (mtype,))
            return
    checks.check(flush_ok and eos, label + ": FLUSH OK + EOS")
    send_msg(sock, MSG_CLOSE)
    mtype, payload, fd = recv_msg(sock)
    if fd >= 0:
        os.close(fd)
    ok = parse_ok(payload) if mtype == MSG_OK else None
    checks.check(mtype == MSG_OK and ok and ok[0] == OK_CLOSE,
                 label + ": CLOSE OK")
    sock.settimeout(2.0)
    try:
        tail = sock.recv(1)
        closed = tail == b""
    except (socket.timeout, ConnectionResetError, OSError):
        closed = True
    checks.check(closed, label + ": connection closed after CLOSE")


def flow_test(path, codec, use_fd, force_idr_every=0, gop=2, frames=5, seed=1,
              label="flow"):
    checks = Checker()
    sock = connect(path)
    w, h = 320, 240
    try:
        ok = open_session(
            sock,
            codec=codec,
            width=w,
            height=h,
            profile=100 if codec == CODEC_AVC else 1,
            level=41 if codec == CODEC_AVC else 123,
            gop=gop,
        )
        checks.check(ok[3] == w and ok[4] == h and ok[5] >= w and
                     ok[6] >= h and ok[7] == 0x3231564E,
                     label + ": OPEN ack NV12 dims/stride")
        data = make_nv12(w, h, seed)
        pts_base = 1000000
        key_count = 0
        total_bs = 0
        cfg_count = 0
        all_pts = []
        for i in range(frames):
            pts = pts_base + i * 33333
            flags = FRAME_FLAG_FORCE_IDR if (
                force_idr_every and i % force_idr_every == 0
            ) else 0
            send_frame(sock, pts, w, h, data, flags=flags, use_fd=use_fd)
            reply, bss = recv_until_ack(sock, OK_FRAME, pts)
            checks.check(
                isinstance(reply, tuple) and reply[0] == OK_FRAME and reply[2] == pts,
                "%s: frame %d FRAME ack pts" % (label, i),
            )
            expect_key = (i == 0) or (
                force_idr_every and i % force_idr_every == 0
            ) or (gop and i % gop == 0)
            for bsp, bsdata in bss:
                if bsp is None:
                    checks.check(False, label + ": short BITSTREAM")
                    continue
                pts_out, bflags = bsp
                total_bs += 1
                all_pts.append(pts_out)
                nals = split_nals(bsdata, codec)
                checks.check(len(nals) > 0 and has_vcl(codec, nals),
                             "%s: bitstream %d has VCL NAL" % (label, total_bs))
                if bflags & BS_FLAG_KEYFRAME:
                    key_count += 1
                    checks.check(
                        has_key_slice(codec, nals),
                        "%s: keyframe %d has IDR slice" % (label, key_count),
                    )
                    checks.check(
                        has_required_ps(codec, nals) and (bflags & BS_FLAG_CONFIG),
                        "%s: keyframe %d self-contained PS+CONFIG" % (label, key_count),
                    )
                if bflags & BS_FLAG_CONFIG:
                    cfg_count += 1
                checks.check(pts_out == pts,
                             "%s: bitstream pts frame %d" % (label, i))
            if expect_key:
                checks.check(any(
                    bsp and (bsp[1] & BS_FLAG_KEYFRAME) for bsp, _ in bss
                ), "%s: frame %d forced/gop keyframe" % (label, i))
            else:
                checks.check(
                    all(not (bsp and (bsp[1] & BS_FLAG_KEYFRAME)) for bsp, _ in bss),
                    "%s: frame %d P-frame not keyframe" % (label, i),
                )
        do_flush_and_close(sock, checks, label)
        expected_keys = 0
        for i in range(frames):
            if (i == 0) or (force_idr_every and i % force_idr_every == 0) or (
                gop and i % gop == 0
            ):
                expected_keys += 1
        checks.check(key_count == expected_keys and total_bs == frames,
                     label + ": keyframe/bitstream counts")
        return checks.passed, checks.failed
    finally:
        sock.close()


def expect_error_case(path, label, build_fn, expected_code=None,
                      expect_close=True):
    passed = 0
    failed = 0
    sock = connect(path)
    try:
        build_fn(sock)
        mtype, payload, fd = recv_msg(sock)
        if fd >= 0:
            os.close(fd)
        code, msg = parse_err(payload) if mtype == MSG_ERROR else (-1, "")
        ok = (mtype == MSG_ERROR and code != -1 and
              (expected_code is None or code == expected_code))
        if ok:
            passed += 1
            print("PASS: " + label + " (code=%d)" % code)
        else:
            failed += 1
            print("FAIL: %s (type=%r code=%s msg=%s)" %
                  (label, mtype, code, msg), file=sys.stderr)
        if expect_close:
            sock.settimeout(2.0)
            try:
                closed = sock.recv(1) == b""
            except (socket.timeout, ConnectionResetError, OSError):
                closed = True
            if closed:
                passed += 1
                print("PASS: " + label + ": closed")
            else:
                failed += 1
                print("FAIL: " + label + ": not closed", file=sys.stderr)
        return passed, failed
    finally:
        sock.close()


def count_fds(pid):
    try:
        return len(os.listdir("/proc/%d/fd" % pid))
    except OSError:
        return -1


def raw_suite(args):
    checks = Checker()
    path = args.socket
    daemon_pid = args.daemon_pid
    baseline = args.baseline_fds
    checks.check(count_fds(daemon_pid) == baseline,
                 "parent fd baseline before raw suite")

    # 1. AVC fd-attached flow (gop=2 -> frames 0,2,4 keyframes).
    p, f = flow_test(path, CODEC_AVC, True, gop=2, frames=5, seed=1,
                     label="raw-avc-fd")
    checks.passed += p
    checks.failed += f
    # 2. HEVC inline flow with FORCE_IDR override (frames 0,1 keyframes).
    p, f = flow_test(path, CODEC_HEVC, False, force_idr_every=1, gop=100,
                     frames=3, seed=2, label="raw-hevc-inline-forceidr")
    checks.passed += p
    checks.failed += f
    # 3. AVC inline flow with FORCE_IDR every 2 frames and huge gop.
    p, f = flow_test(path, CODEC_AVC, False, force_idr_every=2, gop=1000,
                     frames=5, seed=3, label="raw-avc-inline-forceidr")
    checks.passed += p
    checks.failed += f

    # Error cases: each on a fresh session.
    cases = []
    cases.append(("encode-before-open",
                  lambda s: send_frame(
                      s, 1, 320, 240, make_nv12(320, 240), use_fd=False),
                  ERR_NOT_OPEN))
    cases.append(("flush-before-open",
                  lambda s: send_msg(s, MSG_FLUSH),
                  ERR_NOT_OPEN))
    cases.append(("close-payload-nonzero",
                  lambda s: send_msg(s, MSG_CLOSE, b"abcd"),
                  ERR_BAD_REQUEST))
    cases.append(("open-odd-width",
                  lambda s: send_open(s, width=321, height=240),
                  ERR_BAD_REQUEST))
    cases.append(("open-too-wide",
                  lambda s: send_open(s, width=9000, height=240),
                  ERR_UNSUPPORTED))
    cases.append(("open-zero-height",
                  lambda s: send_open(s, width=320, height=0),
                  ERR_UNSUPPORTED))
    cases.append(("open-bad-codec",
                  lambda s: send_open(s, codec=9),
                  ERR_UNSUPPORTED))
    cases.append(("open-bad-rc",
                  lambda s: send_open(s, rc=0),
                  ERR_BAD_REQUEST))
    cases.append(("open-bad-qp",
                  lambda s: send_open(s, qp=52),
                  ERR_BAD_REQUEST))
    cases.append(("open-bad-fps",
                  lambda s: send_open(s, fps_den=0),
                  ERR_BAD_REQUEST))
    cases.append(("open-bad-bitrate",
                  lambda s: send_open(s, bitrate=0),
                  ERR_BAD_REQUEST))
    cases.append(("open-gop-too-large",
                  lambda s: send_open(s, gop=(1 << 20) + 1),
                  ERR_BAD_REQUEST))
    cases.append(("open-unknown-type",
                  lambda s: send_msg(s, 99),
                  ERR_PROTOCOL))
    cases.append(("flush-bad-payload",
                  lambda s: (open_session(s), send_msg(s, MSG_FLUSH, b"x")),
                  ERR_BAD_REQUEST))

    def double_open(s):
        open_session(s)
        send_open(s)

    cases.append(("double-open", double_open, ERR_BAD_REQUEST))

    def short_frame(s):
        open_session(s)
        send_msg(s, MSG_ENCODE_FRAME, b"\0" * 8)

    cases.append(("short-frame-payload", short_frame, ERR_BAD_REQUEST))

    def bad_inline_size(s):
        open_session(s)
        fp = frame_struct.pack(100, 320, 240, 320, 320, 320 * 240, 0, 0, 10, 0)
        send_msg(s, MSG_ENCODE_FRAME, fp + b"\x20" * 10)

    cases.append(("inline-too-small", bad_inline_size, ERR_BAD_REQUEST))

    def fd_with_inline_size(s):
        open_session(s)
        data = make_nv12(320, 240)
        send_frame(
            s, 100, 320, 240, data, use_fd=True, inline_size_override=16
        )

    cases.append(("fd-with-inline-size", fd_with_inline_size, ERR_PROTOCOL))

    def inline_with_fd_size(s):
        open_session(s)
        data = make_nv12(320, 240)
        fp = frame_struct.pack(
            100, 320, 240, 320, 320, 320 * 240, 0, len(data), len(data), 0
        )
        send_msg(s, MSG_ENCODE_FRAME, fp + data)

    cases.append(("inline-with-fd-size", inline_with_fd_size, ERR_BAD_REQUEST))

    def frame_with_inline_dims_mismatch(s):
        open_session(s)
        data = make_nv12(320, 240)
        send_frame(s, 100, 318, 240, data, use_fd=False)

    cases.append(("frame-dims-mismatch", frame_with_inline_dims_mismatch,
                  ERR_BAD_REQUEST))

    def fd_too_small(s):
        open_session(s)
        data = make_nv12(320, 240)
        send_frame(s, 100, 320, 240, data, use_fd=True,
                   fd_size_override=len(data) - 1)

    cases.append(("fd-too-small", fd_too_small, ERR_BAD_REQUEST))

    def frame_after_flush(s):
        open_session(s)
        send_msg(s, MSG_FLUSH)
        # drain OK_FLUSH + EOS
        for _ in range(4):
            mtype, payload, fd = recv_msg(s)
            if fd >= 0:
                os.close(fd)
            if mtype == MSG_EOS:
                break
        send_frame(s, 100, 320, 240, make_nv12(320, 240), use_fd=False)

    cases.append(("frame-after-eos", frame_after_flush, ERR_NOT_OPEN))

    def open_with_fd(s):
        data = make_nv12(320, 240)
        memfd = os.memfd_create("venc-bad-fd", os.MFD_CLOEXEC)
        os.ftruncate(memfd, len(data))
        os.pwrite(memfd, data, 0)
        try:
            payload = open_struct.pack(
                CODEC_AVC, 320, 240, 30, 1, 4000000, RC_VBR, 26, 60, 100, 41, 0
            )
            send_msg(s, MSG_OPEN, payload, fd=memfd)
        finally:
            os.close(memfd)

    cases.append(("open-with-unexpected-fd", open_with_fd, ERR_PROTOCOL))

    def bad_magic(s):
        hdr = struct.pack("<IHHII", 0x12345678, VERSION, MSG_OPEN, 0, 0)
        s.sendall(hdr)

    cases.append(("bad-magic", bad_magic, ERR_PROTOCOL))

    def bad_version(s):
        hdr = struct.pack("<IHHII", MAGIC, 99, MSG_OPEN, 0, 0)
        s.sendall(hdr)

    cases.append(("bad-version", bad_version, ERR_PROTOCOL))

    def oversized_header(s):
        hdr = struct.pack("<IHHII", MAGIC, VERSION, MSG_OPEN, MAX_PAYLOAD + 1, 0)
        s.sendall(hdr)

    cases.append(("oversized-header", oversized_header, ERR_TOO_LARGE))

    for label, fn, code in cases:
        p, f = expect_error_case(path, label, fn, code)
        checks.passed += p
        checks.failed += f

    # Parent still alive and back to fd baseline with no workers.
    time.sleep(0.1)
    checks.check(count_fds(daemon_pid) == baseline,
                 "parent fd baseline after raw suite")
    try:
        with open("/proc/%d/task/%d/children" % (daemon_pid, daemon_pid)) as fh:
            kids = fh.read().strip()
    except OSError:
        kids = ""
    checks.check(kids == "", "no worker children after raw suite")
    print("raw_checks_passed=%d" % checks.passed)
    print("raw_checks_failed=%d" % checks.failed)
    return 0 if checks.failed == 0 else 1


def expect_reject(args):
    checks = Checker()
    sock = connect(args.socket, timeout=5.0)
    try:
        # daemon sends ERROR on accept for unauthorized uid
        mtype, payload, fd = recv_msg(sock)
        if fd >= 0:
            os.close(fd)
        code, msg = parse_err(payload) if mtype == MSG_ERROR else (-1, "")
        print("reject_type=%s" % mtype)
        print("reject_code=%d" % code)
        print("reject_message=%s" % msg.replace("\n", " "))
        print("reject_error_ok=%d" % (1 if mtype == MSG_ERROR and code == args.expected_code else 0))
        sock.settimeout(2.0)
        try:
            closed = sock.recv(1) == b""
        except (socket.timeout, ConnectionResetError, OSError):
            closed = True
        print("reject_closed_ok=%d" % (1 if closed else 0))
        return 0 if (mtype == MSG_ERROR and code == args.expected_code and closed) else 1
    finally:
        sock.close()


def hold_session(args):
    sock = connect(args.socket, timeout=5.0)
    try:
        open_session(sock)
        tmp = args.ready_file + ".tmp"
        with open(tmp, "w") as fh:
            fh.write("ready\n")
        os.replace(tmp, args.ready_file)
        sock.settimeout(0.1)
        deadline = time.time() + args.timeout
        while time.time() < deadline:
            try:
                data = sock.recv(16)
                if data == b"":
                    return 0
            except socket.timeout:
                continue
            except (ConnectionResetError, OSError):
                return 0
        return 0
    finally:
        sock.close()


def busy_suite(args):
    checks = Checker()
    held = []
    try:
        for i in range(args.max_sessions):
            s = connect(args.socket)
            open_session(s)
            held.append(s)
        checks.check(True, "busy: held %d sessions" % args.max_sessions)
        s = connect(args.socket)
        mtype, payload, fd = recv_msg(s)
        if fd >= 0:
            os.close(fd)
        code, _msg = parse_err(payload) if mtype == MSG_ERROR else (-1, "")
        checks.check(mtype == MSG_ERROR and code == ERR_BUSY,
                     "busy: extra session rejected BUSY")
        s.close()
        # Close one held session; daemon reaps worker and accepts new one.
        held.pop().close()
        time.sleep(0.2)
        s2 = connect(args.socket)
        open_session(s2)
        checks.check(True, "busy: new session accepted after release")
        s2.close()
    finally:
        for s in held:
            s.close()
    print("busy_checks_passed=%d" % checks.passed)
    print("busy_checks_failed=%d" % checks.failed)
    return 0 if checks.failed == 0 else 1


def main():
    p = argparse.ArgumentParser()
    sub = p.add_subparsers(dest="cmd", required=True)
    ps = sub.add_parser("raw-suite")
    ps.add_argument("--socket", required=True)
    ps.add_argument("--daemon-pid", type=int, required=True)
    ps.add_argument("--baseline-fds", type=int, required=True)
    ps.set_defaults(func=raw_suite)

    pe = sub.add_parser("expect-reject")
    pe.add_argument("--socket", required=True)
    pe.add_argument("--expected-code", type=int, default=ERR_UNAUTHORIZED)
    pe.set_defaults(func=expect_reject)

    ph = sub.add_parser("hold-session")
    ph.add_argument("--socket", required=True)
    ph.add_argument("--ready-file", required=True)
    ph.add_argument("--timeout", type=float, default=5.0)
    ph.set_defaults(func=hold_session)

    pb = sub.add_parser("busy-suite")
    pb.add_argument("--socket", required=True)
    pb.add_argument("--max-sessions", type=int, required=True)
    pb.set_defaults(func=busy_suite)

    args = p.parse_args()
    try:
        rc = args.func(args)
    except Exception as exc:  # noqa: BLE001
        print("FAIL: exception: %r" % (exc,), file=sys.stderr)
        return 1
    return rc


if __name__ == "__main__":
    sys.exit(main())
