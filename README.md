# Blocking I/O on macOS, Linux and Windows

A collection of small C servers that implement the same echo protocol with
different I/O models, plus a concurrent test client.

## Protocol

The server listens on a TCP port. For each message received from a client it
replies with `Hello stranger! Thanks for the message!`.

## Example programs

| File | Program | I/O model | Platform |
| --- | --- | --- | --- |
| `blocking_socket.c` | `blocking` | Blocking I/O, handles one connection at a time | All |
| `select_socket.c` | `select` | `select(2)` readiness multiplexing (bitmap of fds) | All (Unix) |
| `poll_socket.c` | `poll` | `poll(2)` readiness multiplexing (array of fds) | All (Unix) |
| `epoll_socket.c` | `epoll` | `epoll(7)` kernel event notification | Linux |
| `kqueue_socket.c` | `kqueue` | `kqueue(2)` kernel event notification | macOS / BSD |
| `iouring_socket.c` | `iouring` | `io_uring` submission/completion rings (requires liburing) | Linux |
| `iocp_socket.c` | `iocp` | I/O Completion Ports (overlapped I/O) | Windows |

## Support files

| File | Purpose |
| --- | --- |
| `common.h` / `common.c` | Shared constants, headers and the `PRINT_CALL_RESULT` error-checking macro |
| `tests/client.c` | Concurrent test client; spawns one thread per request (Unix only) |
| `tests/run_tests.sh` | Starts every server binary found in the build directory and runs `client_test` against it |
| `tests/run_tests.ps1` | Windows counterpart: starts `iocp.exe` and runs concurrent TCP clients against it |

## Build

```bash
cmake -S . -B build
cmake --build build
```

Platform-specific targets are skipped automatically:

- `epoll` and `iocp` are only configured on Windows/Linux respectively
- `iouring` is only configured on Linux and additionally needs `liburing`
  (e.g. `apt install liburing-dev`)
- `kqueue` is only configured on macOS/BSD
- On Windows the Unix-only targets (`common`, `select`, `poll`, `blocking`,
  `client_test`, ...) are skipped; `iocp_socket.c` is self-contained and does
  not use `common.h`

## Test

Unix:

```bash
bash tests/run_tests.sh build
```

Windows (PowerShell):

```powershell
pwsh -File tests/run_tests.ps1 build
```

Or manually, where `PORT` is the port to listen on and `CONCURRENCY` is the
number of simultaneous requests:

```bash
./build/select 9099 &
./build/client_test 9099 20
```

## CI

GitHub Actions (`.github/workflows/ci.yml`) builds and tests on
`ubuntu-latest`, `macos-latest` and `windows-latest`.
