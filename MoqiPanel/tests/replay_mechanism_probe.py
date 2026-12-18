# -*- coding: utf-8 -*-
"""Replicate the panel's key-gate replay in one process and find where the
caret stops moving.

Panel replay (PanelActions.cpp): the subclass proc swallows WM_KEYDOWN
(returns 0 without calling the original proc), the engine answer arrives
later, and drainHeld -- running in the OWNER window proc, i.e. OUTSIDE the
subclass callback context -- calls DefSubclassProc to replay the held key.

Variants:
  V1  DefSubclassProc called synchronously INSIDE the subclass proc.
  V2  DefSubclassProc called later from the owner wndproc (WM_APP timer),
      like drainHeld after the async engine reply.
  V3  V2 plus the exact SetKeyboardState/TranslateMessage dance of replayKey.

For each variant: set text, caret to end, synthesize WM_KEYDOWN(VK_HOME),
then read EM_GETSEL. A plain SendMessage(WM_KEYDOWN) with no subclass is the
control group.
"""
import ctypes
import sys
from ctypes import wintypes

user32 = ctypes.windll.user32
kernel32 = ctypes.windll.kernel32

WM_KEYDOWN, WM_KEYUP = 0x0100, 0x0101
WM_APP = 0x8000
WM_NCDESTROY = 0x0002
WM_SETTEXT = 0x000C
EM_SETSEL, EM_GETSEL = 0x00B1, 0x00B0
ES_MULTILINE = 0x0004
WS_CHILD, WS_VISIBLE, WS_POPUP = 0x40000000, 0x10000000, 0x80000000
VK_HOME, VK_LEFT = 0x24, 0x25

user32.DefWindowProcW.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_size_t,
                                  ctypes.c_ssize_t]
user32.DefWindowProcW.restype = ctypes.c_ssize_t
user32.CreateWindowExW.argtypes = [wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR,
                                   wintypes.DWORD, ctypes.c_int, ctypes.c_int,
                                   ctypes.c_int, ctypes.c_int, wintypes.HWND,
                                   wintypes.HMENU, wintypes.HINSTANCE, wintypes.LPVOID]
user32.CreateWindowExW.restype = ctypes.c_void_p
user32.SendMessageW.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_size_t,
                                ctypes.c_ssize_t]
user32.SendMessageW.restype = ctypes.c_ssize_t

SUBCLASSPROC = ctypes.WINFUNCTYPE(ctypes.c_ssize_t, ctypes.c_void_p, ctypes.c_uint,
                                  ctypes.c_size_t, ctypes.c_ssize_t,
                                  ctypes.c_size_t, ctypes.c_size_t)
user32.SetWindowSubclass = ctypes.windll.comctl32.SetWindowSubclass
user32.SetWindowSubclass.argtypes = [ctypes.c_void_p, SUBCLASSPROC, ctypes.c_size_t,
                                     ctypes.c_size_t]
user32.DefSubclassProc = ctypes.windll.comctl32.DefSubclassProc
user32.DefSubclassProc.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_size_t,
                                   ctypes.c_ssize_t]
user32.DefSubclassProc.restype = ctypes.c_ssize_t
user32.RemoveWindowSubclass = ctypes.windll.comctl32.RemoveWindowSubclass
user32.RemoveWindowSubclass.argtypes = [ctypes.c_void_p, SUBCLASSPROC, ctypes.c_size_t]

WNDPROC = ctypes.WINFUNCTYPE(ctypes.c_ssize_t, ctypes.c_void_p, ctypes.c_uint,
                             ctypes.c_size_t, ctypes.c_ssize_t)


class WNDCLASSEXW(ctypes.Structure):
    _fields_ = [("cbSize", wintypes.UINT), ("style", wintypes.UINT),
                ("lpfnWndProc", WNDPROC), ("cbClsExtra", ctypes.c_int),
                ("cbWndExtra", ctypes.c_int), ("hInstance", wintypes.HINSTANCE),
                ("hIcon", wintypes.HICON), ("hCursor", ctypes.c_void_p),
                ("hbrBackground", wintypes.HBRUSH),
                ("lpszMenuName", wintypes.LPCWSTR),
                ("lpszClassName", wintypes.LPCWSTR), ("hIconSm", wintypes.HICON)]


state = {"edit": None, "held": None, "variant": 0, "results": []}


def subclass_proc(edit, msg, wp, lp, subclass_id, ref_data):
    if msg == WM_KEYDOWN and state["edit"] == edit:
        # Hold the key like the panel's onEditKeyDown; replay depends on variant.
        state["held"] = (edit, msg, wp, lp)
        if state["variant"] == 1:
            user32.DefSubclassProc(edit, msg, wp, lp)  # V1: in-context replay
        return 0
    if msg == WM_NCDESTROY:
        user32.RemoveWindowSubclass(edit, ctypes.cast(subclass_proc, SUBCLASSPROC), 1)
    return user32.DefSubclassProc(edit, msg, wp, lp)


SUBPROC_KEEPALIVE = SUBCLASSPROC(subclass_proc)


def owner_proc(hwnd, msg, wp, lp):
    if msg == WM_APP and state["variant"] in (2, 3) and state["held"]:
        edit, message, wp2, lp2 = state["held"]
        if state["variant"] == 3:
            # replayKey's exact dance around TranslateMessage.
            states = ctypes.create_string_buffer(bytes(256))
            user32.SetKeyboardState(ctypes.byref(states))
            m = wintypes.MSG(hwnd=edit, message=message, wParam=wp2, lParam=lp2)
            user32.TranslateMessage(ctypes.byref(m))
        user32.DefSubclassProc(edit, message, wp2, lp2)  # V2/V3: later replay
        state["held"] = None
    return user32.DefWindowProcW(hwnd, msg, wp, lp)


OWNERPROC_KEEPALIVE = WNDPROC(owner_proc)


def main():
    user32.SetProcessDPIAware()
    wc = WNDCLASSEXW()
    wc.cbSize = ctypes.sizeof(wc)
    wc.lpfnWndProc = OWNERPROC_KEEPALIVE
    wc.hInstance = kernel32.GetModuleHandleW(None)
    wc.lpszClassName = "ReplayMechanismProbeHost"
    if not user32.RegisterClassExW(ctypes.byref(wc)):
        print("FAIL RegisterClassExW")
        return 2
    hwnd = user32.CreateWindowExW(0, wc.lpszClassName, "probe",
                                  ctypes.c_uint(WS_POPUP),
                                  0, 0, 100, 100, None, None, wc.hInstance, None)
    if not hwnd:
        print("FAIL CreateWindowExW host")
        return 2

    failures = []

    def expect(ok, message):
        print("  [%s] %s" % ("PASS" if ok else "FAIL", message))
        if not ok:
            failures.append(message)

    def get_sel(edit):
        value = user32.SendMessageW(ctypes.c_void_p(edit), EM_GETSEL, 0, 0)
        low, high = value & 0xFFFF, (value >> 16) & 0xFFFF
        return (low, high) if high >= low else (high, low)

    def set_text(edit, text):
        buf = ctypes.create_unicode_buffer(text)
        user32.SendMessageW(ctypes.c_void_p(edit), WM_SETTEXT, 0,
                            ctypes.addressof(buf))

    def make_edit(subclassed):
        edit = user32.CreateWindowExW(0, "EDIT", "", WS_CHILD | WS_VISIBLE | ES_MULTILINE,
                                      0, 0, 80, 80, ctypes.c_void_p(hwnd), None,
                                      wc.hInstance, None)
        if subclassed:
            if not user32.SetWindowSubclass(ctypes.c_void_p(edit),
                                            SUBPROC_KEEPALIVE, 1, 0):
                print("FAIL SetWindowSubclass")
        return edit

    def run_variant(name, subclassed, variant, want):
        state["variant"] = variant
        state["held"] = None
        edit = make_edit(subclassed)
        set_text(edit, "abcdef")
        user32.SendMessageW(ctypes.c_void_p(edit), EM_SETSEL, 6, 6)
        user32.SendMessageW(ctypes.c_void_p(edit), WM_KEYDOWN, VK_HOME, 0x1 | (0x47 << 16))
        if variant in (2, 3):
            # drainHeld runs on the owner, asynchronously: mimic with WM_APP.
            user32.SendMessageW(ctypes.c_void_p(hwnd), WM_APP, 0, 0)
        got = get_sel(edit)
        expect(got == want, "%s caret==%s (got %s)" % (name, want, got))
        user32.DestroyWindow(ctypes.c_void_p(edit))

    run_variant("control (no subclass, direct SendMessage)", False, 0, (0, 0))
    run_variant("V1 replay inside subclass proc", True, 1, (0, 0))
    run_variant("V2 replay from owner wndproc (like drainHeld)", True, 2, (0, 0))
    run_variant("V3 V2 + SetKeyboardState/TranslateMessage dance", True, 3, (0, 0))

    user32.DestroyWindow(ctypes.c_void_p(hwnd))
    print("replay_mechanism_probe: %s (%d failure(s))"
          % ("PASS" if not failures else "FAIL", len(failures)))
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
