"""The emulator's serial console as a Python object (docs/TESTING.md "Emulator run").

Connects to QEMU's UART0 (tools/qemu/run.sh qemu PORT), keeps every line in a log file,
collects the framebuffer dumps (fb2png.py's format) as they arrive, and sends console
commands. Used by walk.py; also handy from an interactive python3:

    from emu import Emu
    e = Emu(5555, "/tmp/emu.log"); e.wait_for(r"abs> ")
    e.cmd("tap 270 480"); e.settle(); e.save("/tmp/x.png")
"""
import re
import socket
import threading
import time

import fb2png


class Emu:
    def __init__(self, port=5555, log_path="emu.log", host="127.0.0.1", connect_s=60):
        deadline = time.time() + connect_s
        while True:
            try:
                self.sock = socket.create_connection((host, port), timeout=2)
                break
            except OSError:
                if time.time() > deadline:
                    raise
                time.sleep(0.5)
        self.sock.settimeout(0.5)
        self.log = open(log_path, "a", encoding="utf-8", errors="replace")
        self.lines = []      # every line so far
        self.frames = []     # decoded framebuffer dumps, oldest first
        self.last_rx = time.time()
        self.closed = False
        self._partial = ""
        self._fb = []        # lines of the dump being received
        self._lock = threading.Condition()
        threading.Thread(target=self._rx, daemon=True).start()

    # ---- receiving ----

    def _rx(self):
        while not self.closed:
            try:
                data = self.sock.recv(65536)
            except socket.timeout:
                continue
            except OSError:
                break
            if not data:
                break
            text = self._partial + data.decode("utf-8", errors="replace").replace("\r", "")
            parts = text.split("\n")
            self._partial = parts.pop()
            with self._lock:
                self.last_rx = time.time()
                for line in parts:
                    self._line(line)
                # the prompt has no newline: keep it visible to wait_for
                if self._partial.endswith("abs> "):
                    self._line(self._partial)
                    self._partial = ""
                self._lock.notify_all()
        self.closed = True
        with self._lock:
            self._lock.notify_all()

    def _line(self, line):
        self.lines.append(line)
        if line.startswith("QFB "):
            self._fb.append(line)
            return  # the dumps would swamp the log; fb2png.py reads them from frames
        self.log.write(line + "\n")
        self.log.flush()
        if "QEMU-FB BEGIN" in line:
            self._fb = [line]
        elif "QEMU-FB END" in line and self._fb:
            self._fb.append(line)
            for fr in fb2png.frames(self._fb):
                self.frames.append(fr)
            self._fb = []

    # ---- waiting ----

    def mark(self):
        """A position in the output: wait_for(..., since=mark) looks only after it."""
        with self._lock:
            return len(self.lines)

    def wait_for(self, pattern, timeout=60, since=0):
        """Waits for a line matching the regex; returns the match. Raises TimeoutError."""
        rx = re.compile(pattern)
        deadline = time.time() + timeout
        with self._lock:
            i = since
            while True:
                while i < len(self.lines):
                    m = rx.search(self.lines[i])
                    i += 1
                    if m:
                        return m
                left = deadline - time.time()
                if left <= 0 or self.closed:
                    raise TimeoutError(f"no line matching {pattern!r} within {timeout} s")
                self._lock.wait(min(left, 0.5))

    def settle(self, quiet_s=2.0, timeout=60):
        """Waits until the console has been quiet for quiet_s (the UI is idle)."""
        deadline = time.time() + timeout
        while time.time() < deadline:
            with self._lock:
                idle = time.time() - self.last_rx
            if idle >= quiet_s:
                return
            time.sleep(0.2)

    def frame_count(self):
        with self._lock:
            return len(self.frames)

    def wait_frame(self, after, timeout=60, tag=None):
        """Waits for a framebuffer dump newer than frame number `after` (frame_count())."""
        deadline = time.time() + timeout
        with self._lock:
            while True:
                for fr in self.frames[after:]:
                    if tag is None or fr["tag"] == tag:
                        return fr
                left = deadline - time.time()
                if left <= 0 or self.closed:
                    raise TimeoutError("no new screen update")
                self._lock.wait(min(left, 0.5))

    # ---- sending ----

    def cmd(self, line):
        self.log.write(f">>> {line}\n")
        self.sock.sendall(line.encode() + b"\n")

    # ---- screens ----

    def last_frame(self):
        with self._lock:
            return self.frames[-1] if self.frames else None

    def save(self, path, frame=None):
        fr = frame or self.last_frame()
        if fr is None:
            raise RuntimeError("no framebuffer dump yet")
        fb2png.to_image(fr).save(path)
        return path

    def close(self):
        self.closed = True
        try:
            self.sock.close()
        except OSError:
            pass
        self.log.close()
