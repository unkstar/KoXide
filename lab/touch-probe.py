import socket, struct, time
from Xlib import display, X
# 模拟一次触摸：按下 -> 抬起
s = socket.create_connection(("127.0.0.1", 9500), 3)
s.sendall(b"512 384 1\n")
time.sleep(0.2)
s.sendall(b"512 384 0\n")
time.sleep(0.3)
s.close()
d = display.Display(":99")
q = d.screen().root.query_pointer()
print("pointer", q.root_x, q.root_y)
