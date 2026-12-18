# -*- coding: utf-8 -*-
"""Ask the engine directly: is a bare navigation key eaten?

The panel replays not-eaten keys into the input edit (PanelActions.cpp
replayKey). If the engine answers eaten=true for a bare Home/Left/End, the
caret can never move. This probe speaks the daemon pipe protocol exactly like
EngineClient (two-phase FILTER then ON per key), against a private daemon
launched from a fresh sandbox copy, and prints eaten/not-eaten per key.

Everything runs under tests/out/engine-key-sandbox with LOCALAPPDATA
redirected: the user's installed IME is not touched.

Usage:
  python tests/engine_key_probe.py
"""
import ctypes
import json
import os
import shutil
import struct
import subprocess
import sys
import time

user32 = ctypes.windll.user32
kernel32 = ctypes.windll.kernel32

GENERIC_READ = 0x80000000
GENERIC_WRITE = 0x40000000
OPEN_EXISTING = 3
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
ERROR_PIPE_BUSY = 231

CREATE_NO_WINDOW = 0x08000000

WM_KEYDOWN_METHOD_DOWN = "METHOD_FILTER_KEY_DOWN"
WM_KEYUP_METHOD_UP = "METHOD_FILTER_KEY_UP"
ON_DOWN = "METHOD_ON_KEY_DOWN"
ON_UP = "METHOD_ON_KEY_UP"

# US scan codes.
SCANS = {"a": 0x1E, "b": 0x30, "c": 0x2E, "n": 0x31, "i": 0x17, "j": 0x24,
         "t": 0x14, " ": 0x39, "shift": 0x2A, "escape": 0x01,
         "left": 0x4B, "right": 0x4D, "up": 0x48, "down": 0x50,
         "home": 0x47, "end": 0x47}
VKS = {"shift": 0x10, "left": 0x25, "right": 0x27, "up": 0x26, "down": 0x28,
       "home": 0x24, "end": 0x23, " ": 0x20, "escape": 0x1B}

kernel32.CreateFileW.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32, ctypes.c_uint32,
                               ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32,
                               ctypes.c_void_p]
kernel32.CreateFileW.restype = ctypes.c_void_p
kernel32.ReadFile.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_uint32,
                            ctypes.POINTER(ctypes.c_uint32), ctypes.c_void_p]
kernel32.WriteFile.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_uint32,
                             ctypes.POINTER(ctypes.c_uint32), ctypes.c_void_p]
user32.ToUnicodeEx.argtypes = [ctypes.c_uint, ctypes.c_uint, ctypes.c_char_p,
                               ctypes.c_wchar_p, ctypes.c_int, ctypes.c_uint,
                               ctypes.c_void_p]
user32.ToUnicodeEx.restype = ctypes.c_int


def char_code_for(vk, scan):
    """Same contract as PanelActions charCodeFor: ctrl/alt cleared, else 0."""
    states = ctypes.create_string_buffer(bytes(256))
    buf = ctypes.create_unicode_buffer(8)
    hkl = user32.GetKeyboardLayout(0)
    count = user32.ToUnicodeEx(vk, scan, states, buf, 8, 0, hkl)
    return ord(buf[0]) if count == 1 else 0


class PipeClient:
    def __init__(self, pipe_name):
        self.handle = None
        deadline = time.time() + 40
        while time.time() < deadline:
            handle = kernel32.CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE,
                                        0, None, OPEN_EXISTING, 0, None)
            if handle and handle != INVALID_HANDLE_VALUE:
                self.handle = handle
                return
            if kernel32.GetLastError() == ERROR_PIPE_BUSY:
                pass
            time.sleep(0.25)
        raise RuntimeError("pipe not reachable: %s" % pipe_name)

    def read_frame(self, timeout_s=30):
        end = time.time() + timeout_s
        chunk = ctypes.create_string_buffer(64 * 1024)
        got = ctypes.c_uint32(0)
        data = b""
        while time.time() < end:
            if kernel32.ReadFile(self.handle, chunk, 64 * 1024,
                               ctypes.byref(got), None):
                data += chunk.raw[:got.value]
                if len(data) >= 4:
                    size = struct.unpack_from("<I", data, 0)[0]
                    if len(data) >= 4 + size:
                        payload = data[4:4 + size]
                        return json.loads(payload.decode("utf-8"))
            else:
                time.sleep(0.05)
        raise RuntimeError("read_frame timeout")

    def write_frame(self, obj):
        payload = json.dumps(obj).encode("utf-8")
        framed = struct.pack("<I", len(payload)) + payload
        wrote = ctypes.c_uint32(0)
        if not kernel32.WriteFile(self.handle, framed, len(framed),
                                ctypes.byref(wrote), None):
            raise RuntimeError("WriteFile failed")
        return wrote.value

    def close(self):
        if self.handle:
            kernel32.CloseHandle(ctypes.c_void_p(self.handle))
            self.handle = None


def main():
    root = os.path.dirname(os.path.abspath(__file__))
    source = os.path.abspath(os.path.join(root, "..", "dist", "MoqiPanel"))
    sandbox = os.path.abspath(os.path.join(root, "out", "engine-key-sandbox"))
    if os.path.isdir(sandbox):
        shutil.rmtree(sandbox)
    shutil.copytree(source, sandbox,
                    ignore=shutil.ignore_patterns("user", "appdata"))
    os.makedirs(os.path.join(sandbox, "appdata", "MoqiIM"), exist_ok=True)

    pipe_name = "\\\\.\\pipe\\caret-engine-probe-%d" % os.getpid()
    mutex_name = "caret-engine-probe-mutex-%d" % os.getpid()
    env = dict(os.environ)
    env["MOQI_SERVE_PIPE"] = pipe_name
    env["MOQI_SERVE_MUTEX"] = mutex_name
    env["LOCALAPPDATA"] = os.path.join(sandbox, "appdata")
    daemon = subprocess.Popen(
        [os.path.join(sandbox, "MoqiDaemon.exe"), "--serve", "--portable"],
        cwd=sandbox, env=env,
        creationflags=CREATE_NO_WINDOW)
    print("daemon pid=%d sandbox=%s" % (daemon.pid, sandbox))
    failures = []

    def expect(ok, message):
        print("  [%s] %s" % ("PASS" if ok else "FAIL", message))
        if not ok:
            failures.append(message)

    client = None
    try:
        client = PipeClient(pipe_name)
        seq = [0]

        def rpc(method, params, timeout_s=90):
            seq[0] += 1
            want = seq[0]
            request = {"method": method, "seqNum": want}
            request.update(params)
            client.write_frame(request)
            while True:
                reply = client.read_frame(timeout_s)
                if reply.get("seqNum") == want:
                    return reply
                print("    (async frame seq=%s)" % reply.get("seqNum"))

        reply = rpc("METHOD_INIT", {"isWindows8Above": True, "isKeyboardOpen": True,
                                    "isMetroApp": False, "isUiLess": False,
                                    "isConsole": False})
        expect(reply.get("returnValue") == 0 or "returnValue" in reply,
               "METHOD_INIT replied (rc=%s)" % reply.get("returnValue"))
        rpc("METHOD_ON_ACTIVATE", {"isKeyboardOpen": True})
        menu = rpc("METHOD_ON_MENU", {}, timeout_s=120)
        print("  onMenu ready barrier done (keys=%s)" % sorted(menu.keys())[:6])

        def key_event(name):
            vk = VKS.get(name) or ord(name.upper())
            scan = SCANS.get(name) or SCANS.get(name.rstrip("_"))
            return {"charCode": char_code_for(vk, scan), "keyCode": vk,
                    "repeatCount": 1, "scanCode": scan, "isExtended": False}

        def tap(name, check_eaten=None):
            event = {"keyEvent": key_event(name)}
            down = rpc(WM_KEYDOWN_METHOD_DOWN, event)
            eaten = down.get("returnValue", 0) == 1
            if eaten:
                rpc(ON_DOWN, event)
            up = rpc(WM_KEYUP_METHOD_UP, event)
            if up.get("returnValue", 0) == 1:
                rpc(ON_UP, event)
            label = "%-6s down eaten=%d up eaten=%d" % (
                name, down.get("returnValue", 0), up.get("returnValue", 0))
            print("    %s" % label)
            if check_eaten is not None:
                expect(eaten == check_eaten,
                       "%s eaten==%d (got %d)" % (name, check_eaten, eaten))
            return eaten

        def type_word(word):
            for ch in word:
                tap(ch)

        print("== A. English mode (shift tap): bare navigation must pass ==")
        tap("shift")
        for ch in "abc":
            tap(ch)
        for name in ["home", "end", "left", "right"]:
            tap(name, check_eaten=0)

        print("== B. Chinese mode, empty composition: bare navigation ==")
        tap("shift")
        type_word("jintian")
        tap(" ")
        for name in ["home", "end", "left", "right"]:
            tap(name, check_eaten=0)

        print("== C. Chinese mode, active composition: arrows move preedit ==")
        type_word("ni")
        for name in ["left", "right"]:
            eaten = tap(name)
            print("    (composing: %s eaten=%d)" % (name, eaten))
        tap("escape")
    finally:
        if client:
            client.close()
        if daemon.poll() is None:
            daemon.kill()
            try:
                daemon.wait(timeout=10)
            except subprocess.TimeoutExpired:
                pass

    print("engine_key_probe: %s (%d failure(s))"
          % ("PASS" if not failures else "FAIL", len(failures)))
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
