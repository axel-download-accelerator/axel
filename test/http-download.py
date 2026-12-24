# SPDX-License-Identifier: GPL-2.0-or-later
"""Run with make check-http or python3 test/http-download.py ./axel."""

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import re
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Event, Thread
from time import sleep


PAYLOAD = bytes(range(256)) * 1200
LARGE_HEADER = "v" * 900
BAD_BODIES = {
    "/short-chunk": b"b\r\nshort",
    "/invalid-size": b"0x1\r\na\r\n0\r\n\r\n",
    "/overflowing-size": b"F" * 40 + b"\r\n",
    "/oversized-chunk-line": b"1;" + b"a" * 8192 + b"\r\n",
    "/missing-delimiter": b"1\r\nax\r\n0\r\n\r\n",
    "/truncated-trailer": b"0\r\nTrailer: incomplete\r\n",
    "/invalid-trailer": b"0\r\nNo-colon\r\n\r\n",
}


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *_args):
        pass

    def do_GET(self):
        try:
            self.send_download()
        except (BrokenPipeError, ConnectionResetError):
            # Axel's size probe closes the connection after reading headers.
            pass

    def send_download(self):
        path = self.path
        probe_or_range = "Range" in self.headers
        if path in ("/ranged", "/chunked-range"):
            self.send_range(chunked=path == "/chunked-range")
            return

        if path in ("/fragmented", "/too-many-interim"):
            count = 9 if path == "/too-many-interim" else 1
            for _index in range(count):
                self.wfile.write(b"HTTP/1.1 103 Early Hints\r\nLink: </example>\r\n\r\n")

        if path == "/no-content":
            self.send_response(204)
            self.end_headers()
            self.server.finished.wait(10)
            return

        self.send_response(200)
        if path == "/long-request":
            assert all(self.headers[f"X-Large-{i}"] == LARGE_HEADER for i in range(4))
        if (path in ("/fixed", "/fixed-short", "/long-request") or
                (probe_or_range and path in ("/changed-framing", "/bad-after-probe"))):
            self.send_header("Content-Length", str(len(PAYLOAD)))
            self.end_headers()
            data = PAYLOAD[:11] if path == "/fixed-short" else PAYLOAD
            self.wfile.write(data)
            return

        if self.request_version == "HTTP/1.0":
            # Reproduce GitHub's short, close-delimited HTTP/1.0 response.
            self.end_headers()
            self.wfile.write(PAYLOAD[:16384])
            return

        self.send_header("Transfer-Encoding", "Chunked")
        if path == "/chunked-with-length":
            self.send_header("Content-Length", "11")
        if path in ("/duplicate-encoding", "/bad-after-probe"):
            self.send_header("Transfer-Encoding", "chunked")
        if path == "/oversized-headers":
            self.send_header("X-Oversized", "a" * 65536)
        self.end_headers()

        if path in BAD_BODIES:
            self.wfile.write(BAD_BODIES[path])
            return

        terminate = path not in ("/missing-last-chunk", "/changed-framing")
        fragmented = path == "/fragmented" and not probe_or_range
        self.write_chunks(PAYLOAD, terminate=terminate, fragmented=fragmented)
        if terminate and not probe_or_range:
            # Axel must finish at the end of the framing while the socket is open.
            self.server.finished.wait(10)

    def send_range(self, *, chunked):
        match = re.fullmatch(r"bytes=(\d+)-(\d*)", self.headers["Range"])
        start = int(match[1])
        end = int(match[2]) + 1 if match[2] else len(PAYLOAD)
        self.send_response(206)
        self.send_header("Content-Range", f"bytes {start}-{end - 1}/{len(PAYLOAD)}")
        if chunked:
            self.send_header("Transfer-Encoding", "chunked")
        else:
            self.send_header("Content-Length", str(end - start))
        self.end_headers()
        data = PAYLOAD[start:end]
        if chunked:
            self.write_chunks(data)
        else:
            self.wfile.write(data)

    def write_chunks(self, data, *, terminate=True, fragmented=False):
        for chunk in (data[:11], data[11:16384], data[16384:]):
            if not chunk:
                continue
            line = f"{len(chunk):X} ; note=example\r\n".encode()
            if fragmented:
                self.wfile.write(line[:-1])
                sleep(0.02)
                self.wfile.write(line[-1:])
            else:
                self.wfile.write(line)
            self.wfile.write(chunk)
            self.wfile.write(b"\r\n")
        if terminate:
            self.wfile.write(b"0\r\nX-Test: ignored\r\n\r\n")


def check_download(axel, server, path, output, expected_status):
    url = f"http://127.0.0.1:{server.server_port}{path}"
    command = [axel, "-N", "-n", "3", "-T", "2", "-o", str(output)]
    if path == "/long-request":
        for i in range(4):
            command.extend(("-H", f"X-Large-{i}: {LARGE_HEADER}"))
    try:
        result = subprocess.run(command + [url], capture_output=True, text=True,
                                timeout=6, env={**os.environ, "LC_ALL": "C"})
    finally:
        server.finished.set()

    assert result.returncode == expected_status, (path, result.stdout, result.stderr)
    if expected_status == 0:
        expected_body = b"" if path == "/no-content" else PAYLOAD
        assert output.read_bytes() == expected_body, f"Incorrect output for {path}"
    elif path in BAD_BODIES or path in ("/missing-last-chunk", "/changed-framing", "/fixed-short"):
        assert "Incomplete or invalid HTTP response" in result.stdout
    else:
        assert "Invalid or unsupported HTTP response framing" in result.stderr
    print(f"Passed {path}")


def main(axel):
    cases = {
        "/chunked": 0,
        "/chunked-with-length": 0,
        "/fragmented": 0,
        "/no-content": 0,
        "/fixed": 0,
        "/long-request": 0,
        "/ranged": 0,
        "/chunked-range": 0,
        "/missing-last-chunk": 2,
        "/changed-framing": 2,
        "/fixed-short": 2,
        "/bad-after-probe": 2,
        "/duplicate-encoding": 1,
        "/oversized-headers": 1,
        "/too-many-interim": 1,
    }
    cases.update(dict.fromkeys(BAD_BODIES, 2))
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        server.finished = Event()
        worker = Thread(target=server.serve_forever)
        worker.start()
        try:
            with TemporaryDirectory() as directory:
                for path, expected_status in cases.items():
                    server.finished.clear()
                    check_download(axel, server, path, Path(directory) / path[1:], expected_status)
        finally:
            server.shutdown()
            worker.join()


if __name__ == "__main__":
    main(str(Path(sys.argv[1]).resolve()))
