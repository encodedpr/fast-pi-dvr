# Native validation

All build and check targets use `native-compositor/`. From the repository root
in an MSYS2 UCRT64 terminal:

```bash
export PATH=/ucrt64/bin:/usr/bin:$PATH
make -f Makefile.video-compositor -j2 all check
make -f Makefile.video-compositor check-settings native-scene test-person-distance
```

The root Makefile delegates once for all requested goals, including parallel
builds. The direct common-directory entry point is equivalent. Relative
`BUILD_DIR` values are interpreted from `native-compositor/` on both paths;
`BUILD_DIR=../.build-check/my-build` selects a fresh retained output directory.
`clean` preserves prior outputs. Retired root source copies are removed.

The common `check` suite includes the original settings replacement/non-ASCII
and preservation cases, zero-disables/MQTT/pixel checks, renderer/dispatch tests,
the migrated distance estimator assertions, and immediate motion-disable versus
enabled-hold regression. See [common checks](../native-compositor/README.md#checks).

The build-entrypoint regression uses a temporary Makefile for delegation and
checks the real Windows and Linux module paths with GNU Make dry runs. It
never compiles or launches services. The Linux plan does not run Linux tests.

```powershell
python -B tests/test_build_entrypoints.py
```

To validate the four actual Windows outputs with synthetic loopback video:

```powershell
python tests/windows_runtime_smoke.py
# Or choose the same custom directory used for the build:
python tests/windows_runtime_smoke.py --bin-dir .build-check/my-build
```

The smoke test defaults to `.build-check/native-compositor-windows`, or the
`NATIVE_COMPOSITOR_BIN_DIR` environment setting. It launches only the common
`security-video-native.exe` and `encodedpi-motion-tracker.exe`, explicitly points
the compositor at that directory's two model workers and the repository's
retained ONNX models, and disables MQTT. It checks tracker startup/restart,
actual NanoDet/Fast-SCNN inference, and a decoded 1920x1080 output frame.
It stops only its owned process trees. Temporary settings, logs, executable
hashes and the frame remain in a new `.build-check/windows-runtime-*` directory.
The default inference deadline is 120 seconds; `--timeout` and `--ucrt-bin`
can override the deadline and DLL directory. Missing binaries fail before
starting the owned raw-video server.

These synthetic checks establish build routing, Windows execution and pipeline
connectivity. They do not measure detection accuracy, real camera behavior,
sustained performance or Home Assistant/MQTT integration. Linux builds belong
on Skynet; the local migration does not deploy or restart either platform.

Previous Windows settings-fix evidence remains under
`.build-check/windows-settings-20261211T095655Z/`.
