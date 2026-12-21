#!/usr/bin/env python3
"""Local HTTP client tests for GammaFold 5 (timeouts, chunked, limits, paths)."""
import json
import os
import socket
import subprocess
import sys
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "build", "gammafold5")

FAILS = []
PASSES = 0


def check(cond, name, detail=""):
    global PASSES
    if cond:
        PASSES += 1
        print(f"  PASS  http: {name}")
    else:
        FAILS.append(name)
        print(f"  FAIL  http: {name} {detail}", file=sys.stderr)


def recv_request(conn):
    conn.settimeout(3.0)
    buf = b""
    while b"\r\n\r\n" not in buf:
        chunk = conn.recv(8192)
        if not chunk:
            break
        buf += chunk
    head, _, rest = buf.partition(b"\r\n\r\n")
    length = 0
    for line in head.split(b"\r\n")[1:]:
        if line.lower().startswith(b"content-length:"):
            length = int(line.split(b":", 1)[1].strip() or b"0")
    while len(rest) < length:
        chunk = conn.recv(8192)
        if not chunk:
            break
        rest += chunk
    return head + b"\r\n\r\n" + rest


class Server:
    def __init__(self, handler):
        self.handler = handler
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(4)
        self.port = self.sock.getsockname()[1]
        self.thread = threading.Thread(target=self._serve, daemon=True)
        self.thread.start()

    def _serve(self):
        try:
            conn, _ = self.sock.accept()
        except OSError:
            return
        try:
            req = recv_request(conn)
            self.handler(conn, req)
        except Exception:
            pass
        finally:
            try:
                conn.close()
            except OSError:
                pass

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass


def run_ask(url, extra_env=None, timeout=15):
    env = os.environ.copy()
    if extra_env:
        env.update(extra_env)
    t0 = time.monotonic()
    proc = subprocess.run(
        [BIN, "ask", "--url", url, "--model", "test-model", "hello"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=env,
        timeout=timeout,
    )
    return proc, time.monotonic() - t0


def content_response(content):
    payload = {
        "id": "x",
        "choices": [{"index": 0, "message": {"role": "assistant", "content": content}}],
    }
    return json.dumps(payload).encode("utf-8")


def handle_ok_with_record(state):
    def handler(conn, req):
        state["request"] = req
        body = content_response("path-ok")
        conn.sendall(
            b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
            + f"Content-Length: {len(body)}\r\n".encode()
            + b"Connection: close\r\n\r\n"
            + body
        )
    return handler


def handle_chunked(conn, req):
    body = content_response("chunked-ok \u2713")
    chunks = []
    pos = 0
    sizes = [7, 13, 5, 29, 64]
    i = 0
    while pos < len(body):
        size = min(sizes[i % len(sizes)], len(body) - pos)
        chunk = body[pos:pos + size]
        ext = b";probe=1" if i == 0 else b""
        chunks.append(f"{size:x}".encode() + ext + b"\r\n" + chunk + b"\r\n")
        pos += size
        i += 1
    chunks.append(b"0\r\n\r\n")
    conn.sendall(
        b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
        b"Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
        + b"".join(chunks)
    )


def handle_truncated(conn, req):
    conn.sendall(
        b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
        b"Content-Length: 200\r\nConnection: close\r\n\r\n"
        + b"{\"partial\":1"
    )


def handle_500(conn, req):
    body = b"{\"error\":\"boom\"}"
    conn.sendall(
        b"HTTP/1.1 500 Internal Server Error\r\nContent-Type: application/json\r\n"
        + f"Content-Length: {len(body)}\r\n".encode()
        + b"Connection: close\r\n\r\n"
        + body
    )


def handle_huge_headers(conn, req):
    conn.sendall(b"HTTP/1.1 200 OK\r\nX-Big: " + b"A" * 70000 + b"\r\n\r\n")


def handle_huge_content_length(conn, req):
    conn.sendall(
        b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
        b"Content-Length: 20000000\r\nConnection: close\r\n\r\n"
    )


def handle_negative_content_length(conn, req):
    conn.sendall(
        b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
        b"Content-Length: -5\r\nConnection: close\r\n\r\n{}"
    )


def handle_garbage_content_length(conn, req):
    conn.sendall(
        b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
        b"Content-Length: 12abc\r\nConnection: close\r\n\r\n{}"
    )


def handle_bad_chunked(conn, req):
    conn.sendall(
        b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
        b"Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
        b"ZZZ\r\nnot-hex\r\n0\r\n\r\n"
    )


def handle_timeout(conn, req):
    time.sleep(3.2)
    try:
        conn.sendall(b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}")
    except OSError:
        pass


def handle_slow_headers(conn, req):
    conn.sendall(b"HTTP/1.1 200 OK\r\nX-Slow: ")
    for _ in range(4):
        time.sleep(0.4)
        try:
            conn.sendall(b"x")
        except OSError:
            return


def main():
    # 1. Base path support + URL request target.
    state = {}
    srv = Server(handle_ok_with_record(state))
    try:
        proc, _ = run_ask(f"http://127.0.0.1:{srv.port}/proxy/llama")
        check(proc.returncode == 0 and b"path-ok" in proc.stdout,
              "base path response", proc.stderr.decode(errors="replace"))
        req = state.get("request", b"")
        check(req.startswith(b"POST /proxy/llama/v1/chat/completions HTTP/1.1\r\n"),
              "base path request target", req[:120].decode(errors="replace"))
        check(b"Host: 127.0.0.1:" in req, "host header includes port")
    finally:
        srv.close()

    # 2. Chunked transfer decoding with extensions and split chunks.
    srv = Server(handle_chunked)
    try:
        proc, _ = run_ask(f"http://127.0.0.1:{srv.port}")
        check(proc.returncode == 0 and "chunked-ok \u2713".encode() in proc.stdout,
              "chunked response decode", proc.stderr.decode(errors="replace"))
    finally:
        srv.close()

    # 3. Truncated Content-Length.
    srv = Server(handle_truncated)
    try:
        proc, _ = run_ask(f"http://127.0.0.1:{srv.port}")
        check(proc.returncode != 0 and b"truncated HTTP response" in proc.stderr,
              "truncated response rejected", proc.stderr.decode(errors="replace"))
    finally:
        srv.close()

    # 4. HTTP error status.
    srv = Server(handle_500)
    try:
        proc, _ = run_ask(f"http://127.0.0.1:{srv.port}")
        check(proc.returncode != 0 and b"HTTP 500" in proc.stderr,
              "HTTP 500 surfaced", proc.stderr.decode(errors="replace"))
    finally:
        srv.close()

    # 5. Oversized response headers.
    srv = Server(handle_huge_headers)
    try:
        proc, _ = run_ask(f"http://127.0.0.1:{srv.port}")
        check(proc.returncode != 0 and b"headers exceed" in proc.stderr,
              "oversized headers rejected", proc.stderr.decode(errors="replace"))
    finally:
        srv.close()

    # 6. Oversized Content-Length rejected before buffering.
    srv = Server(handle_huge_content_length)
    try:
        proc, _ = run_ask(f"http://127.0.0.1:{srv.port}")
        check(proc.returncode != 0 and b"Content-Length exceeds" in proc.stderr,
              "oversized Content-Length rejected",
              proc.stderr.decode(errors="replace"))
    finally:
        srv.close()

    # 7. Malformed chunked body.
    srv = Server(handle_bad_chunked)
    try:
        proc, _ = run_ask(f"http://127.0.0.1:{srv.port}")
        check(proc.returncode != 0 and b"invalid chunked HTTP response body" in proc.stderr,
              "malformed chunked body rejected", proc.stderr.decode(errors="replace"))
    finally:
        srv.close()

    # 7a. Negative Content-Length rejected.
    srv = Server(handle_negative_content_length)
    try:
        proc, _ = run_ask(f"http://127.0.0.1:{srv.port}")
        check(proc.returncode != 0 and b"invalid HTTP Content-Length" in proc.stderr,
              "negative Content-Length rejected", proc.stderr.decode(errors="replace"))
    finally:
        srv.close()

    # 7b. Non-numeric Content-Length rejected.
    srv = Server(handle_garbage_content_length)
    try:
        proc, _ = run_ask(f"http://127.0.0.1:{srv.port}")
        check(proc.returncode != 0 and b"invalid HTTP Content-Length" in proc.stderr,
              "garbage Content-Length rejected", proc.stderr.decode(errors="replace"))
    finally:
        srv.close()

    # 8. Overall recv deadline timeout.
    srv = Server(handle_timeout)
    try:
        proc, elapsed = run_ask(f"http://127.0.0.1:{srv.port}",
                                {"GF5_LLM_TIMEOUT": "1"})
        check(proc.returncode != 0 and b"timed out" in proc.stderr,
              "response timeout error", proc.stderr.decode(errors="replace"))
        check(0.7 <= elapsed < 2.6,
              "response timeout bounded", f"elapsed={elapsed:.2f}s")
    finally:
        srv.close()

    # 9. Slow header trickle still bounded by overall deadline.
    srv = Server(handle_slow_headers)
    try:
        proc, elapsed = run_ask(f"http://127.0.0.1:{srv.port}",
                                {"GF5_LLM_TIMEOUT": "1"})
        check(proc.returncode != 0 and b"timed out" in proc.stderr,
              "slow header trickle timed out", proc.stderr.decode(errors="replace"))
        check(elapsed < 2.6, "slow header bounded", f"elapsed={elapsed:.2f}s")
    finally:
        srv.close()

    # 10. Invalid URL scheme rejected locally.
    proc, elapsed = run_ask("ftp://127.0.0.1:1")
    check(proc.returncode != 0 and b"only http:// URLs are supported" in proc.stderr,
          "invalid scheme rejected", proc.stderr.decode(errors="replace"))
    check(elapsed < 1.0, "invalid scheme fast", f"elapsed={elapsed:.2f}s")

    if FAILS:
        print(f"http_tests: {len(FAILS)} check(s) failed", file=sys.stderr)
        return 1
    print(f"http_tests: {PASSES} checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
