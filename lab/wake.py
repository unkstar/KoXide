from Xlib import display, X
from Xlib.ext import xtest
d = display.Display(':99')
xtest.fake_input(d, X.MotionNotify, x=1000, y=700)
d.sync()
print('motion sent')