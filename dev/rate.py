# DISPLAY=:0 python3 rate.py, on the Switch, as the desktop user: how many different pictures a second reach the X screen: reads a strip of the root window
import ctypes as C,time
x=C.CDLL("libX11.so.6"); x.XOpenDisplay.restype=C.c_void_p; d=x.XOpenDisplay(None); x.XDefaultRootWindow.argtypes=[C.c_void_p]; x.XDefaultRootWindow.restype=C.c_ulong; r=x.XDefaultRootWindow(d)
class I(C.Structure): _fields_=[("w",C.c_int),("h",C.c_int),("xo",C.c_int),("f",C.c_int),("data",C.POINTER(C.c_char)),("a",C.c_int*5),("bpl",C.c_int)]
x.XGetImage.restype=C.POINTER(I); x.XGetImage.argtypes=[C.c_void_p,C.c_ulong,C.c_int,C.c_int,C.c_uint,C.c_uint,C.c_ulong,C.c_int]; x.XDestroyImage.argtypes=[C.POINTER(I)]
t=time.time(); n=k=0; last=None
while time.time()-t<4:
    i=x.XGetImage(d,r,300,300,500,2,0xffffffff,2); b=C.string_at(i.contents.data,2000); x.XDestroyImage(i); n+=1; k+=b!=last; last=b; time.sleep(.003)
print("strip read %d times, changed %.1f a second"%(n,k/4))
