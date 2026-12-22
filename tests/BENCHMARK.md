# Local performance check

Use a Release build with BUILD_TESTING enabled. Run the following from the
build directory on Linux. Run CTest separately for correctness.

```sh
QT_QPA_PLATFORM=offscreen dbus-run-session -- ./tests/khat-benchmark
```

The test uses a temporary database, fake provider and loopback HTTP server.
The line labeled `idle` includes the list of 10,000 IDs prepared in memory
before seeding SQLite. It is useful for comparing fixture runs. The staged
daemon check below measures the empty process separately. The replay then
processes 100 pages of 100 known IDs. Any metadata request, missing page, unexpected delivery or failed sync
fails the run. Compare repeated runs under the same load and Qt platform.
The fixture itself contributes to PSS and peak RSS. These are comparative
measurements, not estimates of installed desktop memory.

If loopback is unavailable, set `KHAT_TEST_IN_MEMORY=1` to use the in-memory
Gmail fixture. Compare like transports. D-Bus, local IPC and OAuth redirects
still require real sockets.

## Staged daemon check

From a Linux source checkout with test dependencies, configure a separate
staging prefix before building. The desktop and service files embed that
prefix.

```sh
cmake -S . -B build-smoke -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PWD/build-smoke/stage"
cmake --build build-smoke --target khat --parallel 2
cmake --install build-smoke --strip
dbus-run-session -- timeout 30s sh tests/smoke-installed.sh "$PWD/build-smoke/stage"
```

The script uses an empty temporary profile and a private runtime directory.
It checks startup, memory mappings, repeated Settings requests, and shutdown.
Its memory reading excludes live accounts, TLS connections and a real desktop.
PSS depends on the other processes sharing libraries on the machine.
