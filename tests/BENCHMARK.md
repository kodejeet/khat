# Local performance check

Use a Release build with BUILD_TESTING enabled. Run the following from the
build directory on Linux. Run CTest separately for correctness.

```sh
QT_QPA_PLATFORM=offscreen dbus-run-session -- ./tests/khat-benchmark
```

The test uses a temporary database, fake provider and loopback HTTP server.
It measures idle memory before seeding and processes 100 pages of 100 known
IDs. Any metadata request, missing page, unexpected delivery or failed sync
fails the run. Compare repeated runs under the same load and Qt platform.
The fixture itself contributes to PSS and peak RSS. These are comparative
measurements, not estimates of installed desktop memory.

If loopback is unavailable, set `KHAT_TEST_IN_MEMORY=1` to use the in-memory
Gmail fixture. Compare like transports. D-Bus, local IPC and OAuth redirects
still require real sockets.
