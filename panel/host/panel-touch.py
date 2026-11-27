#!/usr/bin/env python3
"""KoXide 宿主触摸桥（自动路由版）：
1. 按设备名枚举副屏触摸屏并 EVIOCGRAB 独占（节点异常时按 /sys major:minor 重建）；
2. 直接查询共享目录下的 lease.sock 获取当前活跃 holder；
3. 自动将触摸事件路由到对应的共享 Unix Socket（<panel_dir>/touch-<holder>.sock 或 touch-x.sock），
   切源瞬间无缝跟随，不再需要手填容器 IP；亦兼容显式 PANEL_TOUCH_HOST TCP 9500 回退。
"""
import ctypes
import glob
import os
import re
import select
import socket
import stat as stmod
import struct
import time

NAME_HINTS = tuple(
    x.strip().lower()
    for x in os.environ.get("KOXIDE_TOUCH_MATCH", "singwon,ctp,touch,ilitek,goodix").split(",")
    if x.strip()
)
FALLBACK_HOST = os.environ.get("PANEL_TOUCH_HOST", "").strip()
FALLBACK_PORT = int(os.environ.get("PANEL_TOUCH_PORT", "9500"))
STATE_FILE = "/run/koxide-touch-route"

EVIOCGRAB = 0x40044590
EV_SYN, EV_KEY, EV_ABS = 0, 1, 3
ABS_X, ABS_Y, BTN_TOUCH = 0, 1, 0x14A
FMT = "llHHi"
SIZE = struct.calcsize(FMT)

KXP_MAGIC = 0x4B4F5850
KXP_VERSION = 1
KXP_CTL_STATUS = 0x51
KXP_STATE = 0x32

libc = ctypes.CDLL(None, use_errno=True)


def find_panel_dir():
    env_dir = os.environ.get("KOXIDE_PANEL_DIR", "").strip()
    candidates = [d for d in (env_dir, "/opt/panel", "/srv/koxide/panel") if d]
    for d in candidates:
        if os.path.exists(os.path.join(d, "lease.sock")):
            return d
    for d in candidates:
        if os.path.isdir(d):
            return d
    return "/opt/panel"


def query_holder(panel_dir):
    """直接通过 SEQPACKET 协议向 lease.sock 查询当前活跃 holder（无子进程开销）"""
    sock_path = os.path.join(panel_dir, "lease.sock")
    if not os.path.exists(sock_path):
        return ""
    sk = None
    try:
        sk = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        sk.settimeout(0.5)
        sk.connect(sock_path)
        hdr = struct.pack("<IBBHII", KXP_MAGIC, KXP_VERSION, KXP_CTL_STATUS, 0, 1, 0)
        sk.send(hdr)
        data = sk.recv(4096)
        if len(data) < 16 + 102:
            return ""
        magic, ver, typ, _flags, _req, plen = struct.unpack_from("<IBBHII", data, 0)
        if magic != KXP_MAGIC or ver != KXP_VERSION or typ != KXP_STATE or plen < 102:
            return ""
        lease_active = struct.unpack_from("<I", data, 16 + 20)[0]
        if not lease_active:
            return ""
        hlen = data[16 + 38]
        if hlen == 0 or hlen > 63:
            return ""
        return data[16 + 39 : 16 + 39 + hlen].decode("utf-8", errors="ignore").strip()
    except Exception:
        return ""
    finally:
        if sk is not None:
            try:
                sk.close()
            except Exception:
                pass


def resolve_target(panel_dir, holder):
    """根据当前 holder 解析目标 endpoint: ('unix', path) 或 ('tcp', (host, port)) 或 None"""
    if holder:
        exact = os.path.join(panel_dir, f"touch-{holder}.sock")
        if os.path.exists(exact):
            return ("unix", exact)
        if holder.startswith("xvfb") or holder.startswith("xorg"):
            xsock = os.path.join(panel_dir, "touch-x.sock")
            if os.path.exists(xsock):
                return ("unix", xsock)
    if FALLBACK_HOST:
        return ("tcp", (FALLBACK_HOST, FALLBACK_PORT))
    return None


def connect_target(ep):
    if ep is None:
        return None
    kind, addr = ep
    try:
        if kind == "unix":
            sk = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            sk.settimeout(2.0)
            sk.connect(addr)
            return sk
        sk = socket.create_connection(addr, timeout=2.0)
        sk.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
        sk.settimeout(2.0)
        return sk
    except Exception:
        return None


def write_route_state(holder, ep):
    try:
        desc = f"{ep[0]}:{ep[1]}" if ep else "none"
        with open(STATE_FILE, "w") as f:
            f.write(f"holder={holder or 'standby'}\ntarget={desc}\n")
    except Exception:
        pass


def node_dev(path):
    try:
        with open(f"/sys/class/input/{os.path.basename(path)}/dev") as f:
            major, minor = f.read().strip().split(":")
            return int(major), int(minor)
    except Exception:
        return None


def ensure_node(path):
    dev = node_dev(path)
    if dev is None:
        return False
    try:
        st = os.stat(path)
        if stmod.S_ISCHR(st.st_mode) and (os.major(st.st_rdev), os.minor(st.st_rdev)) == dev:
            return True
    except FileNotFoundError:
        pass
    try:
        if os.path.exists(path):
            os.unlink(path)
        os.mknod(path, 0o660 | 0o020000, os.makedev(*dev))
        os.chown(path, 0, 6)
    except Exception as e:
        print(f"cannot create {path}: {e}", flush=True)
    return os.path.exists(path)


def find_device():
    cands = []
    for path in sorted(glob.glob("/dev/input/event*"), key=lambda p: int(re.sub(r"\D", "", p) or 0)):
        try:
            with open(f"/sys/class/input/{os.path.basename(path)}/device/name") as f:
                name = f.read().strip()
        except Exception:
            continue
        caps = ""
        try:
            with open(f"/sys/class/input/{os.path.basename(path)}/device/capabilities/abs") as f:
                caps = f.read().strip()
        except Exception:
            pass
        if any(h in name.lower() for h in NAME_HINTS) and caps.strip("0"):
            cands.append((path, name))
    return cands[0] if cands else (None, None)


def close_quiet(sk):
    if sk is not None:
        try:
            sk.close()
        except Exception:
            pass


def main():
    path = None
    while True:
        if path is None or not os.path.exists(path):
            path, name = find_device()
            if path is None:
                print("waiting for touch device...", flush=True)
                time.sleep(3)
                continue
            print(f"touch device: {path} ({name})", flush=True)
        if not ensure_node(path):
            print(f"node {path} unusable, retry", flush=True)
            path = None
            time.sleep(3)
            continue
        try:
            fd = os.open(path, os.O_RDONLY)
        except Exception as e:
            print(f"open {path}: {e}", flush=True)
            path = None
            time.sleep(3)
            continue
        if libc.ioctl(fd, ctypes.c_ulong(EVIOCGRAB), ctypes.c_ulong(1)) != 0:
            print(f"EVIOCGRAB failed errno={ctypes.get_errno()} ({path})", flush=True)
            os.close(fd)
            path = None
            time.sleep(3)
            continue
        print(f"grabbed {path}", flush=True)

        s = None
        cur_ep = None
        cur_holder = None
        last_probe = 0.0
        x = y = 0
        down = False

        while True:
            now = time.monotonic()
            if now - last_probe >= 0.5 or s is None:
                last_probe = now
                pdir = find_panel_dir()
                holder = query_holder(pdir)
                want_ep = resolve_target(pdir, holder)
                if want_ep != cur_ep or holder != cur_holder:
                    if s is not None:
                        close_quiet(s)
                        s = None
                    cur_ep = want_ep
                    cur_holder = holder
                    write_route_state(holder, want_ep)
                    if want_ep is not None:
                        s = connect_target(want_ep)
                        if s is not None:
                            print(f"routed touch -> {holder or 'fallback'} ({want_ep[0]}:{want_ep[1]})", flush=True)
                    else:
                        print(f"touch idle (holder={holder or 'standby'})", flush=True)
                elif s is None and cur_ep is not None:
                    s = connect_target(cur_ep)
                    if s is not None:
                        print(f"reconnected touch -> {cur_holder or 'fallback'} ({cur_ep[0]}:{cur_ep[1]})", flush=True)

            watch = [fd] + ([s] if s is not None else [])
            try:
                r, _, _ = select.select(watch, [], [], 0.5)
            except Exception:
                r = []
            if not r:
                continue
            if s is not None and s in r:
                try:
                    if s.recv(64) == b"":
                        raise ConnectionError("closed")
                except socket.timeout:
                    pass
                except Exception:
                    close_quiet(s)
                    s = None
                    print("touch target closed, will reconnect", flush=True)
                    continue
            if fd not in r:
                continue
            try:
                data = os.read(fd, SIZE * 128)
            except OSError:
                try:
                    libc.ioctl(fd, ctypes.c_ulong(EVIOCGRAB), ctypes.c_ulong(0))
                except Exception:
                    pass
                os.close(fd)
                close_quiet(s)
                path = None
                break
            while len(data) >= SIZE:
                _s, _u, typ, code, val = struct.unpack(FMT, data[:SIZE])
                data = data[SIZE:]
                if typ == EV_ABS:
                    if code == ABS_X:
                        x = val
                    elif code == ABS_Y:
                        y = val
                elif typ == EV_KEY and code == BTN_TOUCH:
                    down = (val == 1)
                elif typ == EV_SYN and s is not None:
                    try:
                        s.sendall(("%d %d %d\n" % (x, y, 1 if down else 0)).encode())
                    except Exception:
                        close_quiet(s)
                        s = None
                        print("send failed, will reconnect", flush=True)
                        break


if __name__ == "__main__":
    main()
