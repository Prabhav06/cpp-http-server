"""Start a private test server and measure complete request/response times."""
import http.client
import subprocess
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

with tempfile.TemporaryDirectory() as temp:
    root = Path(temp) / "www"
    root.mkdir()
    (root / "index.html").write_text("ready")
    (root / "alias").symlink_to("index.html")
    for i in range(33):
        (root / str(i)).write_text(str(i))
    process = subprocess.Popen([str(Path("server").resolve()), "0"], cwd=temp,
                               stdout=subprocess.PIPE, text=True)
    try:
        port = int(process.stdout.readline())

        def request(path="/", method="GET", status=200, expected=b""):
            start = time.perf_counter()
            conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
            try:
                conn.request(method, path)
                r = conn.getresponse()
                assert r.status == status and r.read() == expected
                if path == "/" and status == 200:
                    assert r.getheader("Content-Length") == str(5 if method == "HEAD" else len(expected))
                    assert r.getheader("Content-Type") == "text/html"
            finally:
                conn.close()
            return (time.perf_counter() - start) * 1000

        request(method="HEAD")
        request(method="POST", status=405)
        request("/missing", status=404)
        request("/alias", status=404)
        request("/../a", status=403)
        (root / "index.html").write_text("changed")
        request(expected=b"ready")
        for i in range(33):
            request("/" + str(i), expected=str(i).encode())
        request(expected=b"changed")
        print("clients,requests,rps,p50_ms,p95_ms")
        for workers in (1, 4, 16):
            start = time.perf_counter()
            with ThreadPoolExecutor(workers) as pool:
                times = sorted(pool.map(lambda _: request(expected=b"changed"), range(500)))
            elapsed = time.perf_counter() - start
            print(f"{workers},500,{500/elapsed:.1f},{times[249]:.3f},{times[474]:.3f}")
    finally:
        process.terminate()
        assert process.wait(timeout=8) == 0
