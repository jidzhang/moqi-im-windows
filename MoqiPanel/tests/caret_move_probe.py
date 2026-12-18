# -*- coding: utf-8 -*-
"""Drive the real panel's INPUT EDIT and check whether arrow keys move the caret.

User report: in the first edit box (the input area) the caret cannot be moved
with the keyboard. The panel's key gate holds every key, asks the engine, and
replays not-eaten keys (PanelActions.cpp). This probe launches a private
panel instance from dist/, toggles English and Chinese modes, types text,
presses Home/End/Left/Right via PostMessage (same channel as drive_panel.py),
and reads EM_GETSEL plus the resulting text after each key.

Usage:
  python -I tests/caret_move_probe.py --folder dist/MoqiPanel --out tests/out
"""
import argparse
import os
import subprocess
import sys
import time

import drive_panel as dp

EM_GETSEL = 0x00B0
# US scan codes for navigation keys.
SCAN_NAV = {"left": 0x4B, "right": 0x4D, "home": 0x47, "end": 0x4F,
            "up": 0x48, "down": 0x50}


def get_sel(hwnd):
    value = dp.user32.SendMessageW(ctypes_void(hwnd), EM_GETSEL, 0, 0)
    low = value & 0xFFFF
    high = (value >> 16) & 0xFFFF
    return (low, high) if high >= low else (high, low)


def ctypes_void(handle):
    return dp.ctypes.c_void_p(handle)


def press_nav(hwnd, name, delay=0.08):
    vk = {"left": 0x25, "right": 0x27, "home": 0x24, "end": 0x23,
          "up": 0x26, "down": 0x28}[name]
    scan = SCAN_NAV[name]
    dp.user32.PostMessageW(ctypes_void(hwnd), dp.WM_KEYDOWN, vk, dp.key_param(scan, False))
    time.sleep(delay)
    dp.user32.PostMessageW(ctypes_void(hwnd), dp.WM_KEYUP, vk, dp.key_param(scan, True))
    time.sleep(delay)


def wait_sel(hwnd, want, timeout=3.0):
    """Poll EM_GETSEL until it matches (the gate replays keys asynchronously)."""
    end = time.time() + timeout
    last = None
    while time.time() < end:
        last = get_sel(hwnd)
        if last == want:
            return last
        time.sleep(0.1)
    return last


def wait_text(hwnd, timeout=8.0):
    end = time.time() + timeout
    last = None
    while time.time() < end:
        text = dp.window_text(hwnd)
        if text == last and text:
            return text
        last = text
        time.sleep(0.2)
    return last


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--folder", default=os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "..", "dist", "MoqiPanel"))
    parser.add_argument("--out", default=os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "out"))
    args = parser.parse_args()
    folder = os.path.abspath(args.folder)
    os.makedirs(os.path.abspath(args.out), exist_ok=True)
    failures = []

    def expect(ok, message):
        print("  [%s] %s" % ("PASS" if ok else "FAIL", message))
        if not ok:
            failures.append(message)

    saved_clipboard = dp.clipboard_text()
    sentinel = "moqi-caret-probe-sentinel"

    proc = subprocess.Popen([os.path.join(folder, "MoqiPanel.exe")], cwd=folder)
    print("panel pid=%d" % proc.pid)
    hwnd = None
    deadline = time.time() + 30
    while time.time() < deadline and hwnd is None:
        windows = dp.top_windows(proc.pid)
        hwnd = windows[0] if windows else None
        if hwnd is None and proc.poll() is not None:
            print("FATAL: panel exited early rc=%s" % proc.returncode)
            return 2
        time.sleep(0.2)
    if hwnd is None:
        proc.kill()
        print("FATAL: panel window not found")
        return 2

    controls = {}
    deadline = time.time() + 10
    while time.time() < deadline:
        controls = {cid: (h, cls) for h, cls, cid in dp.child_controls(hwnd)}
        if dp.ID_EDIT in controls and dp.ID_STATUS in controls:
            break
        time.sleep(0.2)
    edit = controls[dp.ID_EDIT][0]
    status = controls[dp.ID_STATUS][0]

    def wait_status(*needles, timeout=60):
        end = time.time() + timeout
        while time.time() < end:
            text = dp.window_text(status)
            if any(n in text for n in needles):
                return text
            time.sleep(0.2)
        return dp.window_text(status)

    try:
        print("== 1. engine ready ==")
        text = wait_status("ready", "failed")
        ready = "ready" in text
        expect(ready, "engine became ready (status: %s)" % text)
        if not ready:
            return 1

        print("== 2. English mode: type abc, then Home/X/End/Y/Left ==")
        dp.press(edit, "shift")
        time.sleep(0.4)
        for ch in "abc":
            dp.press(edit, ch)
        typed = wait_text(edit)
        expect(typed == "abc", "english letters pass through (edit: %r)" % typed)
        sel = wait_sel(edit, (3, 3))
        expect(sel == (3, 3), "caret at end after typing (sel: %s)" % (sel,))

        press_nav(edit, "home")
        sel = wait_sel(edit, (0, 0))
        expect(sel == (0, 0), "Home moves caret to 0 (sel: %s)" % (sel,))
        dp.press(edit, "x")
        typed = wait_text(edit)
        expect(typed == "xabc", "typing after Home lands at caret 0 (edit: %r)" % typed)

        press_nav(edit, "end")
        sel = wait_sel(edit, (4, 4))
        expect(sel == (4, 4), "End moves caret to 4 (sel: %s)" % (sel,))
        dp.press(edit, "y")
        typed = wait_text(edit)
        expect(typed == "xabcy", "typing after End lands at caret 4 (edit: %r)" % typed)

        sel = wait_sel(edit, (5, 5))
        expect(sel == (5, 5), "caret at end after typing y (sel: %s)" % (sel,))
        press_nav(edit, "left")
        sel = wait_sel(edit, (4, 4))
        expect(sel == (4, 4), "Left moves caret 5->4 (sel: %s)" % (sel,))
        press_nav(edit, "right")
        sel = wait_sel(edit, (5, 5))
        expect(sel == (5, 5), "Right moves caret 4->5 (sel: %s)" % (sel,))

        print("== 2b. drag select must NOT auto copy ==")
        dp.set_clipboard_text(sentinel)
        dp.user32.PostMessageW(ctypes_void(edit), dp.WM_LBUTTONDOWN, 1, (8 << 16) | 6)
        time.sleep(0.05)
        dp.user32.PostMessageW(ctypes_void(edit), dp.WM_MOUSEMOVE, 1, (140 << 16) | 8)
        time.sleep(0.05)
        dp.user32.PostMessageW(ctypes_void(edit), dp.WM_LBUTTONUP, 0, (140 << 16) | 8)
        time.sleep(0.5)
        expect(dp.clipboard_text() == sentinel,
               "drag select leaves the clipboard alone (got %r)"
               % (dp.clipboard_text() or "")[:40])
        # The drag moved the caret/selection; park it back at the end of the
        # text so the Chinese-mode step commits where it expects.
        press_nav(edit, "end")
        sel = wait_sel(edit, (5, 5))
        expect(sel == (5, 5), "caret parked back at end (sel: %s)" % (sel,))

        print("== 3. Chinese mode: commit a word, then Home/Left/Right ==")
        dp.press(edit, "shift")
        time.sleep(0.4)
        for ch in "jintian":
            dp.press(edit, ch)
        dp.press(edit, " ")
        typed = wait_text(edit)
        expect(typed == "xabcy今天", "committed word at caret (edit: %r)" % typed)
        sel = wait_sel(edit, (7, 7))
        expect(sel == (7, 7), "caret after commit (sel: %s)" % (sel,))

        press_nav(edit, "home")
        sel = wait_sel(edit, (0, 0))
        expect(sel == (0, 0), "Chinese mode: Home moves caret to 0 (sel: %s)" % (sel,))
        press_nav(edit, "right")
        sel = wait_sel(edit, (1, 1))
        expect(sel == (1, 1), "Chinese mode: Right moves caret 0->1 (sel: %s)" % (sel,))
        press_nav(edit, "left")
        sel = wait_sel(edit, (0, 0))
        expect(sel == (0, 0), "Chinese mode: Left moves caret 1->0 (sel: %s)" % (sel,))

        print("== 4. close ==")
        dp.user32.PostMessageW(ctypes_void(hwnd), dp.WM_CLOSE, 0, 0)
        try:
            proc.wait(timeout=10)
            expect(True, "panel exited on WM_CLOSE (rc=%s)" % proc.returncode)
        except subprocess.TimeoutExpired:
            proc.kill()
            expect(False, "panel did not exit on WM_CLOSE")
    finally:
        if proc.poll() is None:
            proc.kill()
        if saved_clipboard is not None:
            dp.set_clipboard_text(saved_clipboard)

    time.sleep(2.0)
    leftover = subprocess.run(
        ["powershell", "-NoProfile", "-Command",
         "(Get-CimInstance Win32_Process -Filter \"Name='MoqiDaemon.exe'\" | "
         "Where-Object { $_.ExecutablePath -like '*MoqiPanel*' }).ProcessId"],
        capture_output=True, text=True).stdout.strip()
    expect(leftover == "", "no daemon left behind from the panel folder (pid %s)" % leftover)

    print("caret_move_probe: %s (%d failure(s))"
          % ("PASS" if not failures else "FAIL", len(failures)))
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
