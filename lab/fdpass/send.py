#!/usr/bin/env python3
"""发送端：在共享目录建 SOCK_SEQPACKET，创建一个 memfd 并写入标记，经 SCM_RIGHTS 发送。"""
import array, os, socket, sys, time

SOCK = "/opt/panel/fdtest.sock"
try:
    os.unlink(SOCK)
except FileNotFoundError:
    pass

fd = os.memfd_create("kodxide-probe", 0)
os.write(fd, b"KODIDE-MEMFD-OK")
os.lseek(fd, 0, os.SEEK_SET)

srv = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
srv.bind(SOCK)
os.chmod(SOCK, 0o666)
srv.listen(4)
print("listening", SOCK, flush=True)
conn, _ = srv.accept()
msg = b"fd 0 padding"
fds = array.array("i", [fd])
conn.sendmsg([msg], [(socket.SOL_SOCKET, socket.SCM_RIGHTS, fds)])
print("sent fd", fd, flush=True)
time.sleep(1)
conn.close(); srv.close()
print("done", flush=True)
