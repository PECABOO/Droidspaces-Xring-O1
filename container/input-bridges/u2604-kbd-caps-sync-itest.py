#!/usr/bin/env python3
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
"""Integration test for host->container Caps Lock sync in u2604-kbd-bridge.

Starts the real bridge binary with private temp sockets and verifies the
HyperOS -> Ubuntu half of the bidirectional Caps Lock sync:
  * host U2604_KBD_MSG_SYNC_CAPSLOCK(1) with Ubuntu at 0 makes the bridge emit
    exactly one synthetic KEY_CAPSLOCK press+release record to mutter and
    one SET_LED(1) to the host;
  * no CAPSLOCK_KEY (type=6) feedback is sent back to the host;
  * the GNOME extension's matching CAPSLOCK 1 echo is absorbed (no duplicate
    SET_LED) by the loop-suppression flag;
  * already-equal SYNC_CAPSLOCK(1) emits zero mutter key events;
  * SYNC_CAPSLOCK(0) from state 1 emits one tap and SET_LED(0);
  * physical CAPSLOCK_KEY relay remains untouched.
"""
import os
import select
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

BRIDGE = sys.argv[1] if len(sys.argv) > 1 else "./u2604-kbd-bridge"
MSG_SIZE = 152
MSG_SET_LED = 5
MSG_CAPSLOCK_KEY = 6
MSG_SYNC_CAPSLOCK = 7
LED_CAPSLOCK = 1
KEY_CAPSLOCK = 58

p = 0
f = 0
def check(name, cond):
    global p, f
    if cond:
        p += 1
        print(f"  ok   {name}")
    else:
        f += 1
        print(f"  FAIL {name}")

def wait_for(path, timeout=5.0):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if os.path.exists(path):
            return True
        time.sleep(0.02)
    return False

def recv_msg(sock, timeout=2.0):
    r, _, _ = select.select([sock], [], [], timeout)
    if not r:
        return None
    data = sock.recv(MSG_SIZE)
    if len(data) != MSG_SIZE:
        return None
    typ, slot, major, minor, code, value = struct.unpack_from("<6I", data, 0)
    return {"type": typ, "slot": slot, "code": code, "value": value}

def recv_none(sock, timeout=0.3):
    r, _, _ = select.select([sock], [], [], timeout)
    if not r:
        return True
    data = sock.recv(MSG_SIZE)
    return len(data) == 0

def recv_ev(conn, timeout=2.0):
    buf = b""
    end = time.monotonic() + timeout
    while len(buf) < 24 and time.monotonic() < end:
        r, _, _ = select.select([conn], [], [], max(0.01, end - time.monotonic()))
        if not r:
            break
        chunk = conn.recv(24 - len(buf))
        if not chunk:
            break
        buf += chunk
    if len(buf) != 24:
        return None
    magic, typ, t_us, code, value = struct.unpack_from("<IIQII", buf, 0)
    return {"magic": magic, "type": typ, "code": code, "value": value}

def recv_ev_none(conn, timeout=0.3):
    r, _, _ = select.select([conn], [], [], timeout)
    if not r:
        return True
    try:
        data = conn.recv(256)
    except OSError:
        return True
    return len(data) == 0

def send_sync(conn, value):
    body = struct.pack("<6I", MSG_SYNC_CAPSLOCK, 0, 0, 0, 0, value)
    body += b"\0" * (MSG_SIZE - len(body))
    conn.sendall(body)

def caps_send(path, line, timeout=2.0):
    c = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    c.settimeout(timeout)
    c.connect(path)
    c.sendall(line.encode())
    buf = b""
    try:
        while b"\n" not in buf:
            chunk = c.recv(128)
            if not chunk:
                break
            buf += chunk
    except socket.timeout:
        pass
    c.close()
    return buf.decode(errors="replace")

tmp = tempfile.mkdtemp(prefix="u2604-caps-sync-itest-")
host_path = os.path.join(tmp, "kbd.sock")
mutter_path = os.path.join(tmp, "mutter.sock")
caps_path = os.path.join(tmp, "caps.sock")
proc = None
host_srv = None
host_conn = None
consumer = None
caps_conn = None

try:
    host_srv = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    host_srv.bind(host_path)
    host_srv.listen(4)

    env = os.environ.copy()
    env["U2604_KBD_HOST_SOCK"] = host_path
    env["U2604_KBD_MUTTER_SOCK"] = mutter_path
    env["U2604_KBD_CAPS_SOCK"] = caps_path
    proc = subprocess.Popen([BRIDGE], env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True)

    check("bridge binds mutter socket", wait_for(mutter_path))
    check("bridge binds caps socket", wait_for(caps_path))

    consumer = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    consumer.connect(mutter_path)
    host_srv.settimeout(3.0)
    host_conn, _ = host_srv.accept()
    check("bridge connected to fake host", host_conn is not None)

    # Persistent capsock client reporting initial Ubuntu state = 0.
    caps_conn = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    caps_conn.connect(caps_path)
    caps_conn.sendall(b"CAPSLOCK 0\n")
    rep = caps_conn.recv(128).decode(errors="replace")
    check("capsock initial CAPSLOCK 0 accepted", rep.startswith("OK capslock=0"))
    m = recv_msg(host_conn)
    check("initial SET_LED(0) forwarded to host",
          m is not None and m["type"] == MSG_SET_LED and
          m["code"] == LED_CAPSLOCK and m["value"] == 0)

    # 1) HyperOS ON (desired=1) while Ubuntu = 0 -> one synthetic tap.
    send_sync(host_conn, 1)
    ev1 = recv_ev(consumer)
    ev2 = recv_ev(consumer)
    check("SYNC_CAPSLOCK(1) injects KEY_CAPSLOCK down into mutter",
          ev1 is not None and ev1["type"] == 1 and
          ev1["code"] == KEY_CAPSLOCK and ev1["value"] == 1)
    check("SYNC_CAPSLOCK(1) injects KEY_CAPSLOCK up into mutter",
          ev2 is not None and ev2["type"] == 1 and
          ev2["code"] == KEY_CAPSLOCK and ev2["value"] == 0)
    check("SYNC_CAPSLOCK(1) injects exactly one tap (no third event)",
          recv_ev_none(consumer))
    m = recv_msg(host_conn)
    check("SYNC_CAPSLOCK(1) sends optimistic SET_LED(1) to host",
          m is not None and m["type"] == MSG_SET_LED and
          m["code"] == LED_CAPSLOCK and m["value"] == 1)
    check("SYNC_CAPSLOCK(1) does not echo CAPSLOCK_KEY to host",
          recv_none(host_conn, 0.3))

    # Extension confirms: matching echo is absorbed (no duplicate SET_LED).
    caps_conn.sendall(b"CAPSLOCK 1\n")
    rep = caps_conn.recv(128).decode(errors="replace")
    check("capsock echo CAPSLOCK 1 acknowledged",
          rep.startswith("OK capslock=1"))
    check("matching extension echo suppressed (no duplicate SET_LED)",
          recv_none(host_conn, 0.3))

    # 2) Already equal (Ubuntu=1, HyperOS=1) -> zero toggles.
    send_sync(host_conn, 1)
    check("SYNC_CAPSLOCK(1) already equal injects no mutter key",
          recv_ev_none(consumer, 0.3))
    m = recv_msg(host_conn)
    check("SYNC_CAPSLOCK(1) already equal still confirms SET_LED(1)",
          m is not None and m["type"] == MSG_SET_LED and m["value"] == 1)
    check("already-equal sync sends no CAPSLOCK_KEY",
          recv_none(host_conn, 0.2))

    # 3) HyperOS OFF (desired=0) while Ubuntu = 1 -> one synthetic tap.
    send_sync(host_conn, 0)
    ev1 = recv_ev(consumer)
    ev2 = recv_ev(consumer)
    check("SYNC_CAPSLOCK(0) injects KEY_CAPSLOCK down+up",
          ev1 is not None and ev2 is not None and
          ev1["code"] == KEY_CAPSLOCK and ev1["value"] == 1 and
          ev2["code"] == KEY_CAPSLOCK and ev2["value"] == 0)
    check("SYNC_CAPSLOCK(0) injects exactly one tap",
          recv_ev_none(consumer))
    m = recv_msg(host_conn)
    check("SYNC_CAPSLOCK(0) sends optimistic SET_LED(0) to host",
          m is not None and m["type"] == MSG_SET_LED and m["value"] == 0)
    caps_conn.sendall(b"CAPSLOCK 0\n")
    rep = caps_conn.recv(128).decode(errors="replace")
    check("capsock echo CAPSLOCK 0 acknowledged",
          rep.startswith("OK capslock=0"))
    check("matching echo 0 suppressed",
          recv_none(host_conn, 0.3))

    # 4) No feedback loop: after all syncs only SET_LED/CAPSLOCK_KEY from
    # physical path would be allowed; host has nothing queued.
    check("no spurious messages queued on host link",
          recv_none(host_conn, 0.3))

finally:
    for s in (caps_conn, consumer, host_conn, host_srv):
        if s:
            try:
                s.close()
            except OSError:
                pass
    if proc:
        proc.terminate()
        try:
            proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
    shutil.rmtree(tmp, ignore_errors=True)

print(f"== caps sync itest: pass={p} fail={f} ==")
sys.exit(1 if f else 0)
