# -*- coding: utf-8 -*-
"""A/B: does the caret move when keys replay SYNCHRONOUSLY (engine failed)?

Engine-failed mode replays keys inside the subclass callback (holdKey ->
replayKey immediately, PanelActions.cpp), while engine-ready mode replays
later from the owner window proc (drainHeld). If navigation works only in
failed mode, the async/out-of-context replay is the culprit; if it fails in
both, something about the panel's edit itself swallows replayed navigation.

The sandbox gets a 0-byte MoqiDaemon.exe: it still passes the panel's startup
existence check, but CreateProcess fails, so after kMaxConnectAttempts the
panel reports the engine failed and keys pass through.

Usage:
  python tests/caret_failed_engine_probe.py
"""
import argparse
import os
import shutil
import subprocess
import sys
import time

import drive_panel as dp

EM_GETSEL = 0x00B0


def get_sel(hwnd):
    value = dp.user32.SendMessageW(ctypes_void(hwnd), EM_GETSEL, 0, 0)
    low, high = value & 0xFFFF, (value >> 16) & 0xFFFF
    return (low, high) if high >= low else (high, low)


def ctypes_void(handle):
    return dp.ctypes.c_void_p(handle)


def wait_sel(hwnd, want, timeout=3.0):
    end = time.time() + timeout
    last = None
    while time.time() < end:
        last = get_sel(hwnd)
        if last == want:
            return last
        time.sleep(0.1)
    return last


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", default=os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "..", "dist", "MoqiPanel"))
    parser.add_argument("--sandbox", default=os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "out", "caret-failed-engine"))
    args = parser.parse_args()
    source = os.path.abspath(args.source)
    sandbox = os.path.abspath(args.sandbox)
    if os.path.isdir(sandbox):
        shutil.rmtree(sandbox)
    shutil.copytree(source, sandbox, ignore=shutil.ignore_patterns("user"))
    # Valid path, invalid PE: panel startup check passes, spawn always fails.
    open(os.path.join(sandbox, "MoqiDaemon.exe"), "wb").close()

    failures = []

    def expect(ok, message):
        print("  [%s] %s" % ("PASS" if ok else "FAIL", message))
        if not ok:
            failures.append(message)

    proc = subprocess.Popen([os.path.join(sandbox, "MoqiPanel.exe")], cwd=sandbox)
    print("panel pid=%d sandbox=%s" % (proc.pid, sandbox))
    hwnd = None
    deadline = time.time() + 30
    while time.time() < deadline and hwnd is None:
        windows = dp.top_windows(proc.pid)
        hwnd = windows[0] if windows else None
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

    def wait_status(*needles, timeout=45):
        end = time.time() + timeout
        while time.time() < end:
            text = dp.window_text(status)
            if any(n in text for n in needles):
                return text
            time.sleep(0.2)
        return dp.window_text(status)

    try:
        print("== 1. wait for engine-failed passthrough status ==")
        text = wait_status("failed to start", "failed", "ready", timeout=45)
        expect("failed" in text.lower(), "engine failed status shown (status: %s)" % text)

        print("== 2. type abc (synchronous replay), then Home ==")
        for ch in "abc":
            dp.press(edit, ch)
            time.sleep(0.15)
        typed = dp.window_text(edit)
        expect(typed == "abc", "letters land via synchronous replay (edit: %r)" % typed)
        sel = wait_sel(edit, (3, 3))
        expect(sel == (3, 3), "caret at end (sel: %s)" % (sel,))

        # Home: PostMessage down+up, same channel as caret_move_probe.
        vk, scan = 0x24, 0x47
        dp.user32.PostMessageW(ctypes_void(edit), dp.WM_KEYDOWN, vk, dp.key_param(scan, False))
        time.sleep(0.15)
        dp.user32.PostMessageW(ctypes_void(edit), dp.WM_KEYUP, vk, dp.key_param(scan, True))
        time.sleep(0.15)
        sel = wait_sel(edit, (0, 0))
        expect(sel == (0, 0), "FAILED-ENGINE mode: Home moves caret (sel: %s)" % (sel,))

        dp.press(edit, "x")
        typed = dp.window_text(edit)
        expect(typed == "xabc", "typing after Home lands at caret 0 (edit: %r)" % typed)

        print("== 3. close ==")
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

    print("caret_failed_engine_probe: %s (%d failure(s))"
          % ("PASS" if not failures else "FAIL", len(failures)))
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
