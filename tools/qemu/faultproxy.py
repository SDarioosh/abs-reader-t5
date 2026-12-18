"""A small HTTP proxy that puts faults between the emulator and the test ABS server.

The emulator's config.json points at this proxy (10.0.2.2:PROXY_PORT from inside QEMU);
it forwards every request to the throwaway Audiobookshelf container unchanged unless a rule
matches. Used by tools/qemu/scenarios.py; rules are set from the same Python process:

    p = FaultProxy(13379, "http://127.0.0.1:13378"); p.start()
    p.add("GET", r"/api/items/.*/ebook", "truncate", arg=20000, count=1)
    p.down = True      # every request: the connection closes without an answer

Actions: "status" (answer arg = (code, body)), "garbage" (200, not JSON), "truncate" (forward,
but close the connection after arg bytes of the body, keeping the real Content-Length),
"delay" (sleep arg seconds, then forward), "unauth" (401, as an expired access token gets),
"chunked" (forward with Transfer-Encoding: chunked instead of a Content-Length, as some
reverse proxies do; with arg, the connection closes cleanly after the whole 4 KB chunks within
arg bytes, without the last chunk).
count: how many matching requests the rule applies to (None: until removed).
Test-only: listens on all interfaces because QEMU's user network reaches the host from
inside the docker container through the host's network.
"""
import http.client
import re
import socket
import threading
import time
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HOP = {"connection", "keep-alive", "proxy-connection", "transfer-encoding", "te", "trailer",
       "upgrade"}


class Rule:
    def __init__(self, method, path, action, arg=None, count=None):
        self.method = re.compile(method)
        self.path = re.compile(path)
        self.action, self.arg, self.count = action, arg, count
        self.hits = 0


class FaultProxy:
    def __init__(self, port, upstream):
        self.port = port
        u = urllib.parse.urlparse(upstream)
        self.up_host, self.up_port = u.hostname, u.port or 80
        self.rules = []
        self.down = False
        self.log = []          # (time, method, path, status or note)
        self.lock = threading.Lock()
        self.server = None

    # ---- rules ----

    def add(self, method, path, action, arg=None, count=None):
        r = Rule(method, path, action, arg, count)
        with self.lock:
            self.rules.append(r)
        return r

    def clear(self):
        with self.lock:
            self.rules = []
        self.down = False

    def _match(self, method, path):
        with self.lock:
            for r in self.rules:
                if r.count is not None and r.hits >= r.count:
                    continue
                if r.method.fullmatch(method) and r.path.search(path):
                    r.hits += 1
                    return r
        return None

    def requests(self, since=0, path=None):
        with self.lock:
            out = self.log[since:]
        return [x for x in out if path is None or re.search(path, x[2])]

    def mark(self):
        with self.lock:
            return len(self.log)

    def _note(self, method, path, what):
        with self.lock:
            self.log.append((time.time(), method, path, what))

    # ---- serving ----

    def start(self):
        proxy = self

        class H(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *a):  # quiet
                pass

            def _any(self):
                proxy.handle(self)

            do_GET = do_POST = do_PATCH = do_DELETE = do_PUT = do_HEAD = _any

        self.server = ThreadingHTTPServer(("0.0.0.0", self.port), H)
        self.server.daemon_threads = True
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        return self

    def stop(self):
        if self.server:
            self.server.shutdown()
            self.server.server_close()

    def _reply(self, h, code, body, ctype="application/json"):
        data = body.encode() if isinstance(body, str) else body
        h.send_response(code)
        h.send_header("Content-Type", ctype)
        h.send_header("Content-Length", str(len(data)))
        h.send_header("Connection", "close")
        h.end_headers()
        h.wfile.write(data)
        h.close_connection = True

    def handle(self, h):
        method, path = h.command, h.path
        n = int(h.headers.get("Content-Length") or 0)
        body = h.rfile.read(n) if n else None
        if self.down:
            self._note(method, path, "down")
            h.close_connection = True
            try:
                h.connection.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            return
        r = self._match(method, path)
        if r and r.action == "status":
            code, text = r.arg
            self._note(method, path, f"fault {code}")
            return self._reply(h, code, text, "text/plain")
        if r and r.action == "garbage":
            self._note(method, path, "fault garbage")
            return self._reply(h, 200, "<html>not json {{{", "application/json")
        if r and r.action == "unauth":
            if h.headers.get("Authorization"):
                self._note(method, path, "fault 401")
                return self._reply(h, 401, "Unauthorized", "text/plain")
        if r and r.action == "delay":
            time.sleep(r.arg)
        # forward
        try:
            c = http.client.HTTPConnection(self.up_host, self.up_port, timeout=60)
            hdrs = {k: v for k, v in h.headers.items() if k.lower() not in HOP}
            c.request(method, path, body=body, headers=hdrs)
            resp = c.getresponse()
            data = resp.read()
        except OSError as ex:
            self._note(method, path, f"upstream error {ex}")
            return self._reply(h, 502, "bad gateway", "text/plain")
        if r and r.action == "chunked":
            cut = r.arg
            self._note(method, path, f"{resp.status} chunked{' cut at %d' % cut if cut is not None else ''}")
            h.send_response(resp.status)
            for k, v in resp.getheaders():
                if k.lower() in HOP or k.lower() == "content-length":
                    continue
                h.send_header(k, v)
            h.send_header("Transfer-Encoding", "chunked")
            h.end_headers()
            # A cut ends on a chunk boundary with an orderly close (FIN): the client sees a
            # clean end of stream, only the missing last chunk tells it the file is short.
            body = data if cut is None else data[:cut - cut % 4096]
            for i in range(0, len(body), 4096):
                part = body[i:i + 4096]
                h.wfile.write(b"%x\r\n" % len(part) + part + b"\r\n")
            if cut is None:
                h.wfile.write(b"0\r\n\r\n")
            h.wfile.flush()
            if cut is not None:
                h.close_connection = True
                try:
                    h.connection.shutdown(socket.SHUT_WR)
                except OSError:
                    pass
            return
        cut = r.arg if r and r.action == "truncate" else None
        self._note(method, path, f"{resp.status}{' cut at %d' % cut if cut is not None else ''}")
        h.send_response(resp.status)
        for k, v in resp.getheaders():
            if k.lower() in HOP or k.lower() == "content-length":
                continue
            h.send_header(k, v)
        h.send_header("Content-Length", str(len(data)))
        if cut is not None:
            h.send_header("Connection", "close")
        h.end_headers()
        if cut is not None:
            h.wfile.write(data[:cut])
            h.wfile.flush()
            h.close_connection = True
            try:
                h.connection.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            return
        h.wfile.write(data)
