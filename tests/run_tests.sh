#!/usr/bin/env bash
# Runs client_test against every server binary present in the build directory.
# Usage: tests/run_tests.sh [BUILD_DIR]   (default: build)
set -u

BUILD_DIR="${1:-build}"
CLIENT="$BUILD_DIR/client_test"
CONCURRENCY=20
failures=0

if [[ ! -x "$CLIENT" ]]; then
    echo "client_test not found in $BUILD_DIR" >&2
    exit 1
fi

run_case() {
    local name="$1" port="$2"
    local log="/tmp/${name}.server.log"

    if [[ ! -x "$BUILD_DIR/$name" ]]; then
        echo "== SKIP $name (not built on this platform)"
        return 0
    fi

    echo "== TEST $name on port $port"
    "$BUILD_DIR/$name" "$port" >"$log" 2>&1 &
    local pid=$!
    sleep 0.5

    if ! kill -0 "$pid" 2>/dev/null; then
        echo "FAIL $name: server died on startup"
        cat "$log"
        failures=$((failures + 1))
        return 0
    fi

    if "$CLIENT" "$port" "$CONCURRENCY"; then
        echo "PASS $name"
    else
        echo "FAIL $name: client_test reported failures"
        echo "--- last server log lines ---"
        tail -n 50 "$log"
        failures=$((failures + 1))
    fi

    kill "$pid" 2>/dev/null
    wait "$pid" 2>/dev/null
}

run_case blocking 9201
run_case select 9202
run_case poll 9203
run_case kqueue 9204
run_case epoll 9205
run_case iouring 9206

if ((failures > 0)); then
    echo "$failures test(s) failed"
    exit 1
fi
echo "All tests passed"
