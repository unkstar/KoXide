#!/usr/bin/env python3
"""宿主读取触摸屏（按名字枚举，不写死 eventN），EVIOCGRAB 后转发到目标容器 TCP 9500。
节点异常（变成普通文件/丢失）时会按 /sys 里的 major:minor 重建。"""
import os, re, struct, select, socket, time, ctypes, glob, stat as stmod

TARGET = (os.environ.get("PANEL_TOUCH_HOST", "192.168.2.212"), int(os.environ.get("PANEL_TOUCH_PORT", "9500")))
NAME_HINTS = ("singwon", "ctp", "touch", "ilitek", "goodix")
EVIOCGRAB = 0x40044590
EV_SYN, EV_KEY, EV_ABS = 0, 1, 3
ABS_X, ABS_Y, BTN_TOUCH = 0, 1, 0x14a
FMT = "llHHi"
SIZE = struct.calcsize(FMT)

libc = ctypes.CDLL(None, use_errno=True)


def node_dev(path):
    """返回 (major, minor)，来自 /sys/class/input/<eventN>/dev"""
    try:
        with open(f"/sys/class/input/{os.path.basename(path)}/dev") as f:
            major, minor = f.read().strip().split(":")
            return int(major), int(minor)
    except Exception:
        return None


def ensure_node(path):
    """确保 /dev/input/eventN 是字符设备，必要时重建"""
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
    """按名字找触摸设备"""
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
    if not cands:
        return None, None
    return cands[0]


def connect():
    try:
        sk = socket.create_connection(TARGET, timeout=5)
        sk.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
        sk.settimeout(2)
        print(f"connected {TARGET}", flush=True)
        return sk
    except Exception:
        return None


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
        x = y = 0
        down = False
        while True:
            if s is None:
                s = connect()
                if s is None:
                    time.sleep(1)
                    continue
            try:
                r, _, _ = select.select([fd, s], [], [], 2.0)
            except Exception:
                r = []
            if not r:
                continue
            if s in r:
                try:
                    if s.recv(64) == b"":
                        raise ConnectionError("closed")
                except socket.timeout:
                    pass
                except Exception:
                    try:
                        s.close()
                    except Exception:
                        pass
                    s = None
                    print("disconnected, will reconnect", flush=True)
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
                elif typ == EV_SYN:
                    try:
                        s.sendall(("%d %d %d\n" % (x, y, 1 if down else 0)).encode())
                    except Exception:
                        try:
                            s.close()
                        except Exception:
                            pass
                        s = None
                        print("send failed, reconnecting", flush=True)
                        break


if __name__ == "__main__":
    main()
