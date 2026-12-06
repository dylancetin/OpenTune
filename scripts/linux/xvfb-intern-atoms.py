#!/usr/bin/env python3
"""Pre-intern the EWMH/ICCCM atoms a window manager would normally create.

Xvfb runs without a WM, so atoms JUCE looks up with XInternAtom(only_if_exists=True)
(WM_STATE, _NET_WM_WINDOW_TYPE, _MOTIF_WM_HINTS, ...) are missing and JUCE then
sends requests with atom 0, which Xlib's default error handler turns into exit(1).
Atoms live for the lifetime of the X server, so interning them once is enough."""
import ctypes, sys
ATOMS = """WM_PROTOCOLS WM_TAKE_FOCUS WM_DELETE_WINDOW _NET_WM_PING WM_CHANGE_STATE WM_STATE
_NET_WM_WINDOW_TYPE _NET_WM_STATE _NET_WM_STATE_HIDDEN _NET_WM_STATE_FULLSCREEN _NET_WM_MOVERESIZE
_NET_FRAME_EXTENTS _MOTIF_WM_HINTS _NET_WM_ALLOWED_ACTIONS _NET_WM_ACTION_MOVE _NET_WM_ACTION_RESIZE
_NET_WM_ACTION_FULLSCREEN _NET_WM_ACTION_MINIMIZE _NET_WM_ACTION_CLOSE _NET_WM_WINDOW_TYPE_NORMAL
_NET_WM_WINDOW_TYPE_COMBO _NET_WM_WINDOW_TYPE_DIALOG _NET_WM_WINDOW_TYPE_TOOLTIP
_NET_WM_STATE_SKIP_TASKBAR _NET_WM_STATE_ABOVE _NET_WM_STATE_MODAL
_NET_WM_STATE_MAXIMIZED_HORZ _NET_WM_STATE_MAXIMIZED_VERT""".split()
x11 = ctypes.CDLL("libX11.so.6")
x11.XOpenDisplay.restype = ctypes.c_void_p
x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
x11.XInternAtom.restype = ctypes.c_ulong
x11.XInternAtom.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int]
x11.XCloseDisplay.argtypes = [ctypes.c_void_p]
d = x11.XOpenDisplay(None)
if not d:
    sys.exit("xvfb-intern-atoms: cannot open display")
for name in ATOMS:
    x11.XInternAtom(d, name.encode(), 0)
x11.XCloseDisplay(d)
