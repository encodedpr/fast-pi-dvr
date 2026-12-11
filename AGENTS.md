# AGENTS.md

Fast PI DVR is the **Video Composer** module: it reads a 1920×1080 MJPEG stream (four 960×540 camera quadrants) from a separate raw service, runs motion/people/Terrain-Mapper workers, and serves a rendered MJPEG on 8095. It talks to Home Assistant over MQTT. C/C++ built natively on MSYS2 UCRT64.

## Build

- Build file is **`Makefile.video-compositor`**, not `Makefile`.
- The maintained Windows/Linux compositor source is **`native-compositor/`**.
  Build both platforms from its checked `source-inputs.json`; retained
  `.build-check/` source snapshots are historical inputs, not editable forks.
  Every root build/check target delegates to this tree through one recursive
  make invocation. Root C/C++ files remain historical references and must not
  be compiled or edited as a second implementation.
- Build only from an **MSYS2 UCRT64** terminal with the UCRT64 binaries on `PATH`:

  ```bash
  export PATH=/ucrt64/bin:/usr/bin:$PATH
  make -C native-compositor -f Makefile.video-compositor -j2 all check
  ```

- Required UCRT64 packages: GCC/G++, GLib2, OpenCV, libmosquitto, json-c, pkgconf, zlib.
- **Compiles with `-Wall -Wextra -Werror`** (C: `-std=c17`, C++: `-std=c++17`). Any change must build cleanly or the build breaks.
- Common objects and executables are outside the source tree in
  `.build-check/native-compositor-windows/` or `native-compositor-linux/`.
  Prefer a fresh `BUILD_DIR`; the common build has no implicit cleanup.
- `models/*.onnx` are **tracked** in git (not ignored).

## Layout & ownership

- The following active compositor/worker paths are relative to
  `native-compositor/`; root-level copies are historical references only.
- `video_composer.c` — `main()`. Coordinates capture, workers, rendering, the 8095 stream.
- `video_input.c` — connects to the separate raw MJPEG service (default `127.0.0.1:8090`).
- `motion_tracker.c` — motion and people-status workers.
- `motion_mqtt.c`, `terrain_mqtt.c`, `person_mqtt.c` — own each device group's MQTT topics/discovery.
- `mqtt.c` — the **single shared Mosquitto client** used by all three topic modules.
- `terrain_mapper.c` — per-quadrant redraw decisions; `terrain_cache.c` — stores only current scene labels + comparison state, never raw frames.
- `person_finder.cpp`, `terrain_scene.cpp` — the NanoDet and Fast-SCNN model workers; their executables are named `nanodet-people` and `fastscnn-scene`.
- `native_cv.cpp` — shared OpenCV rendering/pixel adapter; `person_distance.c` — nearest-person distance estimate.
- Shared headers: `terrain_mapper.h`, `terrain_cache.h`, `person_distance.h`, `video_input.h`, `mqtt.h`, `*_mqtt.h`.

Workers talk over a small binary protocol on stdin/stdout (subprocess pipes); frames are passed in memory, never temp files. Each worker reads its **own** copy of the raw frame — a worker never receives frames another worker processed.

## Runtime

1. Copy the examples before starting: `settings.conf.example` → `settings.conf`, `people-mqtt.conf.example` → `people-mqtt.conf`.
2. The **raw stream service must already be running** and reachable at its configured host/port.
3. Key env overrides: `VIDEO_COMPOSER_SETTINGS`, `VIDEO_COMPOSER_TOPICS`, `VIDEO_COMPOSER_PEOPLE_MQTT_CONFIG`, `VIDEO_COMPOSER_RAW_HOST`/`_PORT`, `VIDEO_COMPOSER_MQTT_*`, `VIDEO_COMPOSER_SCENE_WORKER`/`_MODEL`, `VIDEO_COMPOSER_PEOPLE_WORKER`/`_MODEL`, and the `*_INPUT_WIDTH`/`*_INPUT_HEIGHT` model-size overrides.
4. Defaults: raw `127.0.0.1:8090`, output `0.0.0.0:8095`, MQTT `127.0.0.1:1883`.
5. Keep MQTT credentials in a protected service environment, not in this source folder.

## Testing

- The common Makefile's `check` target runs portable native tests. Its `tests/`
  directory also contains owned HTTP/dispatch fixtures and actual-model binary
  pipe smoke tests; see `native-compositor/README.md` for platform requirements.
- Common `check` includes the migrated distance assertions and a synthetic worker
  regression for immediate sensitivity-zero disable while retaining enabled holds.
- `python -B tests/test_build_entrypoints.py` checks delegation, parallel goals,
  flag forwarding, legacy-object rejection and non-destructive `clean` without compiling.
- Root aliases: `check-settings` -> `test-settings`, `native-scene` ->
  `test-native-scene`, `motion-tracker` -> `encodedpi-motion-tracker`. Relative
  `BUILD_DIR` is interpreted from `native-compositor/` on both entry points.
- No CI or pre-commit configuration exists here.

## Gotchas

- `settings.conf` and `people-mqtt.conf` are gitignored (they may hold broker credentials); `.o`, the executables, and `.build-check/` are too.
- ONNX model input shapes are **fixed**: Fast-SCNN is 960×540, NanoDet is 416×416. Changing a size requires exporting a model for that shape.
- `person_distance_scale_px_m` (default `1000`) is an approximate monocular estimate, not a real depth measurement — tune it against a person at a known distance.
- The repo lives at "Fast PI DVR". PowerShell is the host shell; native Windows
  compilation uses the installed `C:\msys64` UCRT64 environment, not host GCC.
