# C++17 static HTTP server

A Linux loopback server for studying concurrent request handling. Run from the repository root with GCC and Python 3.

```sh
g++ -Wall -Wextra -O2 -pthread -std=c++17 main.cpp -o server
python3 check.py 2> /tmp/server-test.log
./server 8080
```

Visit http://127.0.0.1:8080/ and use Ctrl+C to stop accepting connections and drain outstanding work.

The accept loop dispatches sockets through a condition variable to four workers. A 64-entry backlog in the application bounds queued work and overflow gets a best-effort 503. Each connection handles one GET or HEAD. There is an 8 KiB header cap and socket timeouts. Status codes go to stderr.

Files must be regular files in www with a single simple name, at most 1 MiB. A 32-entry LRU uses a hash map and linked list. Readers share immutable file contents and disk I/O happens outside the lock. Restart to refresh cached files. No TLS, persistent connections, request bodies or full HTTP compliance. Keep this demo local.

check.py exercises responses, cache retention and eviction, missing paths, symlinks and clean shutdown. results.csv is one local run of 500 warm requests per concurrency level for a seven-byte file, each opening a fresh connection. The Python client and server share a machine. The timings include client overhead and do not predict production capacity.
