#!/usr/bin/env python3
"""接收端：收到 fd 后独立读取内容，验证跨 LXC 传递。"""
import array, os, socket, sys

SOCK = "/opt/panel/fdtest.sock"
s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
s.connect(SOCK)
msg, anc, flags, addr = s.recvmsg(64, socket.CMSG_SPACE(4 * 4))
got = None
for level, typ, data in anc:
    if level == socket.SOL_SOCKET and typ == socket.SCM_RIGHTS:
        arr = array.array("i")
        arr.frombytes(data[:len(data) - (len(data) % 4)])
        got = arr[0]
print("recv msg", msg, "fd", got, flush=True)
if got is None:
    sys.exit(2)
os.lseek(got, 0, os.SEEK_SET)
print("content:", os.read(got, 64).decode(), flush=True)
s.close()
