#!/usr/bin/env python3
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# test_vdec_raw.py - synthetic bitstream generators and raw protocol tests for
# T74 Phase 1 u2604-vdec zero-copy DMA-BUF bridge.

import argparse
import array
import mmap
import os
import select
import socket
import struct
import sys
import time

MAGIC = 0x43454456
VERSION = 1
HDR_SIZE = 16
MAX_PAYLOAD = 16 * 1024 * 1024 + 16

MSG_OPEN = 1
MSG_OPEN_OK = 2
MSG_PACKET = 3
MSG_FRAME = 4
MSG_RELEASE_FRAME = 5
MSG_FLUSH = 6
MSG_FLUSH_OK = 7
MSG_EOS = 8
MSG_ERROR = 9

CODEC_AVC = 1
CODEC_HEVC = 2
CODEC_AV1 = 3
CODEC_VP9 = 4

PKT_KEYFRAME = 1
PKT_CONFIG = 2
PKT_EOS = 4

FRAME_EOS = 1
FRAME_ZERO_COPY_DMABUF = 2

FOURCC_NV12 = 0x3231564E

ERR_UNAUTHORIZED = 2
ERR_TOO_LARGE = 6


def start_code():
    return b"\x00\x00\x00\x01"


def gen_annexb(path, codec, frames, width, height, big_frame_bytes=0):
    out = bytearray()
    if codec == "avc":
        sps = b"\x67\x42\xc0\x1e\xda\x02\x80\xbf\xe5\xc0\x44\x33\x44\x55"
        pps = b"\x68\xce\x3c\x80\x44\x55\x66"
        idr_prefix = b"\x65\x80"
        non_idr_prefix = b"\x41\x80"
        params = [sps, pps]
    elif codec == "hevc":
        vps = b"\x40\x01\x0c\x01\xff\xff\x01\x60\x00\x00\x03\x00\x90\x00\x00\x03\x00\x00\x03\x00\x5d\xac\x59"
        sps = b"\x42\x01\x01\x01\x60\x00\x00\x03\x00\x90\x00\x00\x03\x00\x00\x03\x00\x5d\xa0\x02\x80\x80\x2d\x16\x59\x59\xa4\x93\x2b\xc0\x5a\x02\x00\x00\x03\x00\x02\x00\x00\x03\x00\x32\x10"
        pps = b"\x44\x01\xc1\x72\xb4\x62\x40"
        idr_prefix = b"\x26\x01\x80"
        non_idr_prefix = b"\x02\x01\x80"
        params = [vps, sps, pps]
    else:
        raise ValueError("gen-annexb supports avc/hevc only")

    for i in range(frames):
        if i == 0:
            for nal in params:
                out += start_code() + nal
        if i == 0:
            payload_len = 32
            if big_frame_bytes > 0:
                payload_len = big_frame_bytes
            prefix = idr_prefix
        else:
            payload_len = 16
            prefix = non_idr_prefix
        # Avoid 00 00 01 sequences in filler data.
        filler = (b"\xa5\x5a\xc3\x3c" * ((payload_len // 4) + 1))[:payload_len]
        out += start_code() + prefix + filler
    with open(path, "wb") as f:
        f.write(out)


def gen_ivf(path, codec, frames, width, height):
    if codec == "av1":
        fourcc = b"AV01"
    elif codec == "vp9":
        fourcc = b"VP90"
    else:
        raise ValueError("gen-ivf supports av1/vp9 only")
    header = struct.pack(
        "<4sHH4sHHIIII",
        b"DKIF",
        0,
        32,
        fourcc,
        width,
        height,
        30,
        1,
        frames,
        0,
    )
    with open(path, "wb") as f:
        f.write(header)
        for i in range(frames):
            payload = (b"\x12\x34\x56\x78" * 4)
            f.write(struct.pack("<IQ", len(payload), i))
            f.write(payload)


class ProtoError(RuntimeError):
    pass


class Conn:
    def __init__(self, path, timeout=5.0):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(timeout)
        self.sock.connect(path)
        self.timeout = timeout
        self._cmsg_flags = getattr(socket, "MSG_CMSG_CLOEXEC", 0)

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass

    def send_msg(self, mtype, payload=b"", fd=None, flags=0):
        hdr = struct.pack("<IHHII", MAGIC, VERSION, mtype, len(payload), flags)
        if fd is None:
            self.sock.sendall(hdr + payload)
            return
        anc = [
            (
                socket.SOL_SOCKET,
                socket.SCM_RIGHTS,
                array.array("i", [fd]).tobytes(),
            )
        ]
        sent = self.sock.sendmsg([hdr], anc)
        if sent < len(hdr):
            self.sock.sendall(hdr[sent:])
        if payload:
            self.sock.sendall(payload)

    def _recv_exact(self, n, collect_fd):
        data = bytearray()
        fds = []
        while len(data) < n:
            if collect_fd:
                raw, anc, _flags, _addr = self.sock.recvmsg(
                    n - len(data), socket.CMSG_SPACE(16), self._cmsg_flags
                )
            else:
                raw, anc, _flags, _addr = self.sock.recvmsg(
                    n - len(data), 0, self._cmsg_flags
                )
            if not raw:
                raise EOFError("peer closed connection")
            for level, ctype, cdata in anc:
                if level == socket.SOL_SOCKET and ctype == socket.SCM_RIGHTS:
                    arr = array.array("i")
                    usable = len(cdata) - (len(cdata) % arr.itemsize)
                    arr.frombytes(cdata[:usable])
                    fds.extend(arr)
            data += raw
        return bytes(data), fds

    def recv_msg(self):
        hdr_data, fds = self._recv_exact(HDR_SIZE, True)
        magic, version, mtype, plen, flags = struct.unpack("<IHHII", hdr_data)
        if magic != MAGIC:
            raise ProtoError(f"bad magic 0x{magic:08x}")
        if version != VERSION:
            raise ProtoError(f"bad version {version}")
        if plen > MAX_PAYLOAD:
            raise ProtoError(f"oversize payload {plen}")
        if plen:
            payload, more_fds = self._recv_exact(plen, True)
            fds.extend(more_fds)
        else:
            payload = b""
        fd = None
        if fds:
            fd = fds[0]
            for extra in fds[1:]:
                os.close(extra)
        return mtype, payload, fd, flags

    def open_session(self, codec_id, width, height, csd=b"", low_latency=0):
        payload = struct.pack(
            "<IIIII", codec_id, width, height, low_latency, len(csd)
        ) + csd
        self.send_msg(MSG_OPEN, payload)
        mtype, resp, fd, _flags = self.recv_msg()
        if fd is not None:
            os.close(fd)
        if mtype == MSG_ERROR:
            raise ProtoError(f"OPEN rejected: {parse_error(resp)}")
        if mtype != MSG_OPEN_OK:
            raise ProtoError(f"unexpected OPEN response type {mtype}")
        if len(resp) < 24:
            raise ProtoError("OPEN_OK too short")
        return struct.unpack("<IIIIII", resp[:24])

    def send_packet(self, pts_us, pkt_flags, data=b""):
        payload = struct.pack("<QII", pts_us, pkt_flags, 0) + data
        self.send_msg(MSG_PACKET, payload)

    def send_eos(self, pts_us=0):
        self.send_packet(pts_us, PKT_EOS, b"")

    def release_frame(self, frame_id):
        self.send_msg(MSG_RELEASE_FRAME, struct.pack("<Q", frame_id))

    def send_flush(self, flush_id):
        self.send_msg(MSG_FLUSH, struct.pack("<Q", flush_id))


def parse_error(payload):
    if len(payload) < 8:
        return (0, "")
    code, _res = struct.unpack("<II", payload[:8])
    msg = payload[8:128].split(b"\x00", 1)[0].decode("ascii", "replace")
    return (code, msg)


def parse_frame(payload):
    if len(payload) < 56:
        raise ProtoError("FRAME payload too short")
    vals = struct.unpack("<QqIIIIIIQII", payload[:56])
    return {
        "frame_id": vals[0],
        "pts_us": vals[1],
        "width": vals[2],
        "height": vals[3],
        "stride": vals[4],
        "slice_height": vals[5],
        "y_offset": vals[6],
        "uv_offset": vals[7],
        "dmabuf_size": vals[8],
        "frame_flags": vals[9],
        "reserved": vals[10],
    }


def verify_frame_fd(fd, fp):
    if fd is None:
        return False, "missing fd"
    try:
        size = fp["dmabuf_size"]
        if size <= 0 or size > 512 * 1024 * 1024:
            return False, f"bad dmabuf_size {size}"
        mm = mmap.mmap(fd, size, flags=mmap.MAP_SHARED, prot=mmap.PROT_READ)
        try:
            width = fp["width"]
            height = fp["height"]
            stride = fp["stride"]
            y_off = fp["y_offset"]
            if width <= 0 or height <= 0 or stride < width:
                return False, "bad layout"
            rows = sorted(set([0, height // 4, height // 2, (3 * height) // 4, height - 1]))
            for row in rows:
                if row < 0 or row >= height:
                    continue
                start = y_off + row * stride
                if start + width > size:
                    return False, "row out of bounds"
                line = mm[start:start + width]
                if any(b != 0 for b in line):
                    return True, "ok"
            return False, "all sampled luma zero"
        finally:
            mm.close()
    finally:
        os.close(fd)


def count_pid_fds(pid):
    try:
        return len(os.listdir(f"/proc/{pid}/fd"))
    except OSError:
        return -1


def wait_pid_fds(pid, baseline, timeout=3.0):
    deadline = time.monotonic() + timeout
    last = -1
    while time.monotonic() < deadline:
        last = count_pid_fds(pid)
        if last == baseline:
            return True, last
        time.sleep(0.02)
    return False, last


class RawSuite:
    def __init__(self, socket_path, daemon_pid, baseline_fds):
        self.socket_path = socket_path
        self.daemon_pid = daemon_pid
        self.baseline_fds = baseline_fds
        self.passed = 0
        self.failed = 0

    def check(self, name, cond, detail=""):
        if cond:
            self.passed += 1
            print(f"PASS raw: {name}")
        else:
            self.failed += 1
            print(f"FAIL raw: {name}: {detail}")

    def test_normal_flow(self):
        c = Conn(self.socket_path)
        try:
            csd = (
                start_code()
                + b"\x67\x42\xc0\x1e\xda\x02\x80\xbf\xe5\xc0\x44\x33\x44\x55"
                + start_code()
                + b"\x68\xce\x3c\x80\x44\x55\x66"
            )
            ok = c.open_session(CODEC_AVC, 64, 64, csd=csd)
            self.check(
                "normal_open_ok",
                ok == (64, 64, 64, 64, FOURCC_NV12, 6),
                f"got {ok}",
            )
            for i in range(3):
                flags = PKT_KEYFRAME if i == 0 else 0
                c.send_packet(i * 33333, flags, b"\xa5" * (32 + i))
            prev_id = 0
            all_ok = True
            details = []
            for i in range(3):
                mtype, payload, fd, _flags = c.recv_msg()
                if mtype != MSG_FRAME:
                    all_ok = False
                    details.append(f"type={mtype}")
                    if fd is not None:
                        os.close(fd)
                    break
                fp = parse_frame(payload)
                good, why = verify_frame_fd(fd, fp)
                if not good:
                    all_ok = False
                    details.append(why)
                if fp["pts_us"] != i * 33333:
                    all_ok = False
                    details.append(f"pts {fp['pts_us']}")
                if fp["frame_id"] <= prev_id:
                    all_ok = False
                    details.append("non-monotonic frame_id")
                prev_id = fp["frame_id"]
                if not (fp["frame_flags"] & FRAME_ZERO_COPY_DMABUF):
                    all_ok = False
                    details.append("missing ZERO_COPY flag")
                if (
                    fp["dmabuf_size"] != 64 * 64 * 3 // 2
                    or fp["uv_offset"] != 64 * 64
                    or fp["stride"] != 64
                    or fp["slice_height"] != 64
                ):
                    all_ok = False
                    details.append(f"bad layout {fp}")
                c.release_frame(fp["frame_id"])
            self.check("normal_frames_fd_mmap_release", all_ok, "; ".join(details))
            c.send_eos(3 * 33333)
            mtype, payload, fd, _flags = c.recv_msg()
            if fd is not None:
                os.close(fd)
            eos_ok = mtype == MSG_EOS
            if eos_ok and len(payload) >= 16:
                sent, released = struct.unpack("<QQ", payload[:16])
                eos_ok = sent >= 3 and released >= 0
            self.check("normal_eos", eos_ok, f"type={mtype} len={len(payload)}")
        finally:
            c.close()

    def test_large_packet(self):
        c = Conn(self.socket_path)
        try:
            c.open_session(CODEC_AVC, 64, 64)
            big = b"\xa5" * (1024 * 1024)
            c.send_packet(1234, PKT_KEYFRAME, big)
            mtype, payload, fd, _flags = c.recv_msg()
            ok = False
            detail = ""
            if mtype == MSG_FRAME:
                fp = parse_frame(payload)
                good, why = verify_frame_fd(fd, fp)
                ok = good
                detail = why
                c.release_frame(fp["frame_id"])
            else:
                if fd is not None:
                    os.close(fd)
                detail = f"type={mtype}"
            self.check("large_packet_1mib", ok, detail)
            c.send_eos(2000)
            mtype, payload, fd, _flags = c.recv_msg()
            if fd is not None:
                os.close(fd)
            self.check("large_packet_eos", mtype == MSG_EOS, f"type={mtype}")
        finally:
            c.close()

    def test_backpressure(self):
        c = Conn(self.socket_path)
        try:
            c.open_session(CODEC_AVC, 64, 64)
            for i in range(12):
                c.send_packet(i * 1000, PKT_KEYFRAME if i == 0 else 0, b"\x5a" * 16)
            held_ids = []
            held_ok = True
            for i in range(6):
                c.sock.settimeout(2.0)
                mtype, payload, fd, _flags = c.recv_msg()
                if mtype != MSG_FRAME:
                    held_ok = False
                    if fd is not None:
                        os.close(fd)
                    break
                fp = parse_frame(payload)
                good, _why = verify_frame_fd(fd, fp)
                if not good:
                    held_ok = False
                held_ids.append(fp["frame_id"])
            self.check(
                "backpressure_first_6_frames",
                held_ok and len(held_ids) == 6,
                f"held={len(held_ids)}",
            )
            c.sock.settimeout(0.25)
            seventh_before = False
            try:
                mtype, payload, fd, _flags = c.recv_msg()
                seventh_before = True
                if fd is not None:
                    os.close(fd)
            except (socket.timeout, TimeoutError):
                seventh_before = False
            except EOFError:
                seventh_before = True
            self.check(
                "backpressure_blocks_7th_while_6_held",
                not seventh_before,
                "received 7th frame before releasing",
            )
            c.release_frame(held_ids[0])
            held_ids = held_ids[1:]
            c.sock.settimeout(2.0)
            mtype, payload, fd, _flags = c.recv_msg()
            got7 = False
            if mtype == MSG_FRAME:
                fp = parse_frame(payload)
                good, _why = verify_frame_fd(fd, fp)
                got7 = good
                held_ids.append(fp["frame_id"])
            elif fd is not None:
                os.close(fd)
            self.check("backpressure_release_unblocks_7th", got7, f"type={mtype}")
            # Release all currently held, then drain remaining frames.
            for fid in held_ids:
                c.release_frame(fid)
            total = 7
            drain_ok = True
            c.sock.settimeout(2.0)
            while total < 12:
                mtype, payload, fd, _flags = c.recv_msg()
                if mtype != MSG_FRAME:
                    drain_ok = False
                    if fd is not None:
                        os.close(fd)
                    break
                fp = parse_frame(payload)
                good, _why = verify_frame_fd(fd, fp)
                if not good:
                    drain_ok = False
                c.release_frame(fp["frame_id"])
                total += 1
            self.check(
                "backpressure_all_12_frames_no_drop",
                drain_ok and total == 12,
                f"total={total}",
            )
            c.send_eos(12000)
            mtype, payload, fd, _flags = c.recv_msg()
            if fd is not None:
                os.close(fd)
            self.check("backpressure_eos", mtype == MSG_EOS, f"type={mtype}")
        finally:
            c.close()

    def test_flush(self):
        c = Conn(self.socket_path)
        try:
            c.open_session(CODEC_AVC, 64, 64)
            for i in range(5):
                c.send_packet(1000 + i * 1000, PKT_KEYFRAME if i == 0 else 0, b"\x33" * 16)
            # Read two frames, release one and deliberately hold the other.
            mtype1, payload1, fd1, _ = c.recv_msg()
            if mtype1 != MSG_FRAME or fd1 is None:
                raise ProtoError("flush test missing first frame")
            fp1 = parse_frame(payload1)
            verify_frame_fd(fd1, fp1)
            c.release_frame(fp1["frame_id"])
            mtype2, payload2, fd2, _ = c.recv_msg()
            if mtype2 != MSG_FRAME or fd2 is None:
                raise ProtoError("flush test missing second frame")
            fp2 = parse_frame(payload2)
            verify_frame_fd(fd2, fp2)
            held_id = fp2["frame_id"]
            c.send_flush(77)
            flush_ok = False
            flush_id = None
            max_old_id = held_id
            while True:
                mtype, payload, fd, _ = c.recv_msg()
                if mtype == MSG_FRAME:
                    if fd is not None:
                        os.close(fd)
                    fp = parse_frame(payload)
                    max_old_id = max(max_old_id, fp["frame_id"])
                    continue
                if mtype == MSG_FLUSH_OK:
                    if len(payload) >= 8:
                        flush_id = struct.unpack("<Q", payload[:8])[0]
                    flush_ok = flush_id == 77
                    break
                if fd is not None:
                    os.close(fd)
                break
            self.check("flush_ok", flush_ok, f"flush_id={flush_id}")
            for i in range(2):
                c.send_packet(90000 + i * 3333, PKT_KEYFRAME if i == 0 else 0, b"\x77" * 20)
            new_ok = True
            new_pts = []
            for _ in range(2):
                c.sock.settimeout(2.0)
                mtype, payload, fd, _ = c.recv_msg()
                if mtype != MSG_FRAME or fd is None:
                    new_ok = False
                    if fd is not None:
                        os.close(fd)
                    break
                fp = parse_frame(payload)
                good, _ = verify_frame_fd(fd, fp)
                if not good:
                    new_ok = False
                new_pts.append(fp["pts_us"])
                if fp["frame_id"] <= max_old_id:
                    new_ok = False
                c.release_frame(fp["frame_id"])
            self.check(
                "flush_new_frames_after_seek",
                new_ok and new_pts == [90000, 93333],
                f"pts={new_pts}",
            )
            c.send_eos(100000)
            mtype, payload, fd, _ = c.recv_msg()
            if fd is not None:
                os.close(fd)
            self.check("flush_eos", mtype == MSG_EOS, f"type={mtype}")
        finally:
            c.close()

    def test_oversize(self):
        c = Conn(self.socket_path)
        try:
            hdr = struct.pack(
                "<IHHII", MAGIC, VERSION, MSG_PACKET, MAX_PAYLOAD + 1, 0
            )
            c.sock.sendall(hdr)
            mtype, payload, fd, _ = c.recv_msg()
            if fd is not None:
                os.close(fd)
            code, msg = parse_error(payload) if mtype == MSG_ERROR else (0, "")
            self.check(
                "oversize_rejected_error",
                mtype == MSG_ERROR and code == ERR_TOO_LARGE,
                f"type={mtype} code={code} msg={msg}",
            )
            closed = False
            try:
                c.sock.settimeout(1.0)
                data = c.sock.recv(1)
                closed = data == b""
            except (ConnectionResetError, BrokenPipeError):
                closed = True
            except (socket.timeout, TimeoutError):
                closed = False
            self.check("oversize_connection_closed", closed, "socket stayed open")
        finally:
            c.close()

    def test_abrupt_disconnect(self):
        all_ok = True
        detail = ""
        for i in range(5):
            c = Conn(self.socket_path)
            try:
                c.open_session(CODEC_AVC, 64, 64)
                for j in range(8):
                    c.send_packet(j * 1000, PKT_KEYFRAME if j == 0 else 0, b"\x42" * 16)
                held = 0
                for _ in range(3):
                    mtype, payload, fd, _ = c.recv_msg()
                    if mtype != MSG_FRAME or fd is None:
                        if fd is not None:
                            os.close(fd)
                        break
                    fp = parse_frame(payload)
                    verify_frame_fd(fd, fp)
                    held += 1
                # Force RST close without releasing held leases.
                c.sock.setsockopt(
                    socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0)
                )
            finally:
                c.close()
            ok, last = wait_pid_fds(self.daemon_pid, self.baseline_fds, 3.0)
            if not ok:
                all_ok = False
                detail = f"iter={i} fds={last} baseline={self.baseline_fds}"
                break
        self.check(
            "abrupt_disconnect_releases_all_fds",
            all_ok,
            detail,
        )

    def test_responsive_after_cleanup(self):
        c = Conn(self.socket_path)
        try:
            c.open_session(CODEC_AVC, 64, 64)
            c.send_packet(0, PKT_KEYFRAME, b"\x99" * 8)
            mtype, payload, fd, _ = c.recv_msg()
            ok = False
            if mtype == MSG_FRAME and fd is not None:
                fp = parse_frame(payload)
                ok, _ = verify_frame_fd(fd, fp)
                c.release_frame(fp["frame_id"])
            elif fd is not None:
                os.close(fd)
            c.send_eos(1000)
            mtype2, payload2, fd2, _ = c.recv_msg()
            if fd2 is not None:
                os.close(fd2)
            self.check(
                "daemon_responsive_after_cleanup",
                ok and mtype2 == MSG_EOS,
                f"frame_type={mtype} eos_type={mtype2}",
            )
        finally:
            c.close()

    def test_max_sessions(self):
        conns = []
        try:
            for _ in range(4):
                c = Conn(self.socket_path)
                c.sock.settimeout(2.0)
                conns.append(c)
            # 5th connection should be rejected with VDEC_ERR_BUSY (7).
            c5 = Conn(self.socket_path)
            try:
                c5.sock.settimeout(2.0)
                mtype, payload, fd, _ = c5.recv_msg()
                if fd is not None:
                    os.close(fd)
                code, _msg = parse_error(payload) if mtype == MSG_ERROR else (0, "")
                self.check(
                    "max_sessions_5th_rejected_busy",
                    mtype == MSG_ERROR and code == 7,
                    f"type={mtype} code={code}",
                )
            finally:
                c5.close()
        finally:
            for c in conns:
                c.close()
        ok, last = wait_pid_fds(self.daemon_pid, self.baseline_fds, 3.0)
        self.check(
            "max_sessions_fds_clean",
            ok,
            f"fds={last} baseline={self.baseline_fds}",
        )

    def run(self):
        self.test_normal_flow()
        self.test_large_packet()
        self.test_backpressure()
        self.test_flush()
        self.test_oversize()
        self.test_abrupt_disconnect()
        self.test_responsive_after_cleanup()
        self.test_max_sessions()
        print(f"raw_checks_passed={self.passed}")
        print(f"raw_checks_failed={self.failed}")
        return 0 if self.failed == 0 else 1


def expect_reject(socket_path, expected_code):
    c = Conn(socket_path)
    try:
        payload = struct.pack("<IIIII", CODEC_AVC, 64, 64, 0, 0)
        try:
            c.send_msg(MSG_OPEN, payload)
        except (BrokenPipeError, ConnectionResetError):
            pass
        mtype, resp, fd, _ = c.recv_msg()
        if fd is not None:
            os.close(fd)
        code, msg = parse_error(resp) if mtype == MSG_ERROR else (0, "")
        ok = mtype == MSG_ERROR and code == expected_code
        print(f"reject_error_ok={1 if ok else 0}")
        print(f"reject_code={code}")
        print(f"reject_msg={msg}")
        closed = False
        try:
            c.sock.settimeout(1.0)
            closed = c.sock.recv(1) == b""
        except (ConnectionResetError, BrokenPipeError):
            closed = True
        except (socket.timeout, TimeoutError):
            closed = False
        print(f"reject_closed_ok={1 if closed else 0}")
        return 0 if (ok and closed) else 1
    finally:
        c.close()


def hold_session(socket_path, ready_file, timeout):
    """Open a live decode session, verify one frame, then keep the socket open
    until the server closes it (used to test parent SIGTERM killing an active
    isolated worker)."""
    c = Conn(socket_path)
    try:
        c.open_session(CODEC_AVC, 64, 64)
        c.send_packet(0, PKT_KEYFRAME, b"\x5a" * 16)
        mtype, payload, fd, _flags = c.recv_msg()
        if mtype != MSG_FRAME or fd is None:
            if fd is not None:
                os.close(fd)
            raise ProtoError(f"hold-session expected FRAME, got type {mtype}")
        fp = parse_frame(payload)
        good, why = verify_frame_fd(fd, fp)
        if not good:
            raise ProtoError(f"hold-session frame verification failed: {why}")
        c.release_frame(fp["frame_id"])
        with open(ready_file, "w", encoding="ascii") as f:
            f.write(str(os.getpid()))
        c.sock.settimeout(timeout)
        try:
            while True:
                data = c.sock.recv(1)
                if not data:
                    break
        except (ConnectionResetError, BrokenPipeError, socket.timeout, TimeoutError):
            pass
        return 0
    finally:
        c.close()


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("gen-annexb")
    p.add_argument("--codec", required=True, choices=["avc", "hevc"])
    p.add_argument("--frames", required=True, type=int)
    p.add_argument("--width", required=True, type=int)
    p.add_argument("--height", required=True, type=int)
    p.add_argument("--out", required=True)
    p.add_argument("--big-frame-bytes", type=int, default=0)

    p = sub.add_parser("gen-ivf")
    p.add_argument("--codec", required=True, choices=["av1", "vp9"])
    p.add_argument("--frames", required=True, type=int)
    p.add_argument("--width", required=True, type=int)
    p.add_argument("--height", required=True, type=int)
    p.add_argument("--out", required=True)

    p = sub.add_parser("raw-suite")
    p.add_argument("--socket", required=True)
    p.add_argument("--daemon-pid", required=True, type=int)
    p.add_argument("--baseline-fds", required=True, type=int)

    p = sub.add_parser("expect-reject")
    p.add_argument("--socket", required=True)
    p.add_argument("--expected-code", required=True, type=int)

    p = sub.add_parser("hold-session")
    p.add_argument("--socket", required=True)
    p.add_argument("--ready-file", required=True)
    p.add_argument("--timeout", type=float, default=5.0)

    args = ap.parse_args()
    if args.cmd == "gen-annexb":
        gen_annexb(
            args.out,
            args.codec,
            args.frames,
            args.width,
            args.height,
            args.big_frame_bytes,
        )
        return 0
    if args.cmd == "gen-ivf":
        gen_ivf(args.out, args.codec, args.frames, args.width, args.height)
        return 0
    if args.cmd == "raw-suite":
        suite = RawSuite(args.socket, args.daemon_pid, args.baseline_fds)
        return suite.run()
    if args.cmd == "expect-reject":
        return expect_reject(args.socket, args.expected_code)
    if args.cmd == "hold-session":
        return hold_session(args.socket, args.ready_file, args.timeout)
    return 2


if __name__ == "__main__":
    sys.exit(main())
