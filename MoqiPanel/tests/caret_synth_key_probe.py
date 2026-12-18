# -*- coding: utf-8 -*-
"""Minimal in-process probe: does a synthetic WM_KEYDOWN move the caret in a
plain multiline EDIT control?

The panel replays a not-eaten key by calling DefSubclassProc with the held
WM_KEYDOWN (see PanelActions.cpp replayKey). This probe checks the underlying
assumption on a bare EDIT control in our own process: set text, put the caret
at the end, post WM_KEYDOWN(VK_LEFT/VK_HOME), then read EM_GETSEL.
"""
import ctypes
import sys
from ctypes import wintypes

user32 = ctypes.windll.user32
WM_KEYDOWN, WM_KEYUP = 0x0100, 0x0101
WM_SETTEXT = 0x000C
EM_SETSEL, EM_GETSEL = 0x00B1, 0x00B0
ES_MULTILINE = 0x0004
WS_CHILD = 0x40000000
WS_VISIBLE = 0x10000000
WS_POPUP = 0x80000000
VK_LEFT, VK_HOME, VK_END, VK_RIGHT = 0x25, 0x24, 0x23, 0x27

user32.CreateWindowExW.argtypes = [wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR,
                                   wintypes.DWORD, ctypes.c_int, ctypes.c_int,
                                   ctypes.c_int, ctypes.c_int, wintypes.HWND,
                                   wintypes.HMENU, wintypes.HINSTANCE, wintypes.LPVOID]
user32.SendMessageW.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_size_t,
                                ctypes.c_ssize_t]
user32.SendMessageW.restype = ctypes.c_ssize_t
user32.DefWindowProcW.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_size_t,
                                  ctypes.c_ssize_t]
user32.DefWindowProcW.restype = ctypes.c_ssize_t

WNDPROC = ctypes.WINFUNCTYPE(ctypes.c_ssize_t, ctypes.c_void_p, ctypes.c_uint,
                             ctypes.c_size_t, ctypes.c_ssize_t)


class WNDCLASSEXW(ctypes.Structure):
    _fields_ = [("cbSize", wintypes.UINT),
                ("style", wintypes.UINT),
                ("lpfnWndProc", WNDPROC),
                ("cbClsExtra", ctypes.c_int),
                ("cbWndExtra", ctypes.c_int),
                ("hInstance", wintypes.HINSTANCE),
                ("hIcon", wintypes.HICON),
                ("hCursor", ctypes.c_void_p),
                ("hbrBackground", wintypes.HBRUSH),
                ("lpszMenuName", wintypes.LPCWSTR),
                ("lpszClassName", wintypes.LPCWSTR),
                ("hIconSm", wintypes.HICON)]


def main():
    user32.SetProcessDPIAware()
    wc = WNDCLASSEXW()
    wc.cbSize = ctypes.sizeof(wc)
    wc.lpfnWndProc = WNDPROC(user32.DefWindowProcW)
    wc.hInstance = ctypes.windll.kernel32.GetModuleHandleW(None)
    wc.lpszClassName = "CaretSynthProbeHost"
    if not user32.RegisterClassExW(ctypes.byref(wc)):
        print("FAIL RegisterClassExW")
        return 2
    hwnd = user32.CreateWindowExW(0, wc.lpszClassName, "probe", ctypes.c_uint(WS_POPUP),
                                  0, 0, 100, 100, None, None, wc.hInstance, None)
    if not hwnd:
        print("FAIL CreateWindowExW host")
        return 2
    edit = user32.CreateWindowExW(0, "EDIT", "", WS_CHILD | WS_VISIBLE | ES_MULTILINE,
                                  0, 0, 80, 80, ctypes.c_void_p(hwnd), None,
                                  wc.hInstance, None)
    if not edit:
        print("FAIL CreateWindowExW edit")
        return 2

    failures = []

    def expect(ok, message):
        print("  [%s] %s" % ("PASS" if ok else "FAIL", message))
        if not ok:
            failures.append(message)

    def set_text(text):
        buf = ctypes.create_unicode_buffer(text)
        user32.SendMessageW(ctypes.c_void_p(edit), WM_SETTEXT, 0,
                            ctypes.addressof(buf))

    def set_sel(start, end):
        user32.SendMessageW(ctypes.c_void_p(edit), EM_SETSEL, ctypes.c_size_t(start), ctypes.c_ssize_t(end))

    def get_sel():
        value = user32.SendMessageW(ctypes.c_void_p(edit), EM_GETSEL, 0, 0)
        low = value & 0xFFFF
        high = (value >> 16) & 0xFFFF
        # Return value packs start/end when text is under 64K chars.
        return (low, high) if high >= low else (high, low)

    def press_key(vk, scan=0):
        param = ctypes.c_ssize_t(1 | (scan << 16))
        user32.SendMessageW(ctypes.c_void_p(edit), WM_KEYDOWN, vk, param)
        user32.SendMessageW(ctypes.c_void_p(edit), WM_KEYUP, vk, param)

    cases = []
    set_text("abcdef")
    set_sel(6, 6)
    press_key(VK_LEFT, 0x4B)
    cases.append((get_sel(), (5, 5), "VK_LEFT at end -> caret 5"))

    set_sel(6, 6)
    press_key(VK_HOME, 0x47)
    cases.append((get_sel(), (0, 0), "VK_HOME -> caret 0"))

    set_sel(0, 0)
    press_key(VK_END, 0x4F)
    cases.append((get_sel(), (6, 6), "VK_END -> caret 6"))

    set_sel(0, 0)
    press_key(VK_RIGHT, 0x4D)
    cases.append((get_sel(), (1, 1), "VK_RIGHT at 0 -> caret 1"))

    for got, want, message in cases:
        expect(got == want, "%s (got %s want %s)" % (message, got, want))

    user32.DestroyWindow(ctypes.c_void_p(hwnd))
    print("caret_synth_key_probe: %s (%d failure(s))"
          % ("PASS" if not failures else "FAIL", len(failures)))
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
