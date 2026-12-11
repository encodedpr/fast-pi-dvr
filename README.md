# Video Composer

Video Composer is one module with separate motion, people, and Terrain Mapper workers. It reads an MJPEG input stream, coordinates the workers, and serves a rendered MJPEG stream. The raw stream server remains a separate service.

## Frame flow

1. The raw service supplies a 1920×1080 frame containing four independent 960×540 camera views.
2. Motion tracking, NanoDet, and Terrain Mapper each work from that original frame. A worker never receives frames processed by another worker.
3. Terrain Mapper checks each quadrant for a persistent scene change and minimum light. The separate scene cache keeps only the current segmentation labels and comparison state; it does not cache raw video frames.
4. Video Composer draws the cached labels, motion contours, and current people boxes over each new raw frame and serves the 1920×1080 output.

## Source layout

- [`native-compositor/`](native-compositor/README.md) is the maintained portable compositor source for both Windows and Linux. Build artifacts retain the same `source-inputs.json` identity across platforms; versioned `.build-check/` snapshots are provenance and rollback inputs.
- `native-compositor/video_composer.c` coordinates capture, workers, rendering, and the output stream. Its `video_input.c` connects to the separate raw MJPEG service using GIO streams.
- Every root Makefile build and test target delegates to the common tree in a single recursive build. Root-level C/C++ sources remain historical references; no build target compiles them. See [migration and preserved behavior](docs/native-migration.md).
- The following filenames are relative to `native-compositor/`: `motion_tracker.c` runs the motion and people status workers. `motion_mqtt.c`, `terrain_mqtt.c`, and `person_mqtt.c` own each device group's topics and discovery.
- `mqtt.c` owns the single Mosquitto client shared by motion, terrain, and people.
- `terrain_mapper.c` owns per-quadrant redraw decisions; `terrain_cache.c` stores only the current scene labels and comparison state.
- `person_finder.cpp` and `terrain_scene.cpp` are separate NanoDet and Fast-SCNN model workers. Their executable names remain `nanodet-people` and `fastscnn-scene`.
- `native_cv.cpp` contains the shared OpenCV rendering/pixel adapter; `person_distance.c` estimates the nearest detected person globally and in each quadrant.
- `models/` contains the bundled Fast-SCNN and NanoDet ONNX weights.
- `topics.conf` configures motion and Terrain Mapper topics. `people-mqtt.conf.example` separately configures People Detector topics and HA discovery. All three topic modules use the same broker connection.
- `settings.conf.example` contains shared runtime settings, including the global MQTT switch and distance calibration.

## Home Assistant controls

MQTT discovery creates a Motion Tracker device, a People Detector device, and a Terrain Mapper device. The global motion entity remains `binary_sensor.encodedpi_motion`, with one binary sensor per quadrant. People detection has a global sensor, one binary sensor per quadrant, and estimated distance sensors globally and per quadrant.

Motion sensitivity and person confidence sensitivity each have four independent 0–10 settings; setting one to 0 disables that detector for that quadrant. Terrain Mapper redraw sensitivity remains 1–10, and minimum light is independently adjustable per quadrant from 0–255 grayscale luma. The Video Composer keeps the last segmentation map until that quadrant passes both its change and light thresholds.

Set `mqtt_enabled=off` in `settings.conf` to stop all MQTT connections and HA updates while leaving the local workers running. Set `enabled=off` in `people-mqtt.conf` to clear and disable only the People Detector HA entities while motion and Terrain Mapper MQTT remain active.

Person distance uses `person_distance_scale_px_m` from `settings.conf`. The formula is `scale / detected_box_height_pixels`; the default `1000` is only a starting calibration. Adjust it against a person at a known distance. This is an approximate monocular estimate, not camera depth measurement.

## Linux and Windows with MSYS2

The module builds on Linux and as a native Windows application with MSYS2 UCRT64. The Windows build uses GLib/GIO for portable stream, subprocess, and socket handling. Required UCRT64 packages are GCC/G++, GLib2, OpenCV, libmosquitto, json-c, pkgconf, and zlib; MSYS2 `make` is used from `/usr/bin`.

From an MSYS2 UCRT64 terminal, with the UCRT64 binaries on `PATH`, build the module:

```bash
export PATH=/ucrt64/bin:/usr/bin:$PATH
cd "/c/Users/samch/dev-not-work/Fast PI DVR"
make -C native-compositor -f Makefile.video-compositor -j2 all check
```

The root compatibility entry point is equivalent:

```sh
make -f Makefile.video-compositor -j2 all check
```

Both entry points accept the common targets and command-line compiler/linker
overrides. Relative `BUILD_DIR` values are always relative to `native-compositor/`;
for example `BUILD_DIR=../.build-check/my-build`. `motion-tracker` aliases the
`encodedpi-motion-tracker` output, `check-settings` aliases `test-settings`, and
`native-scene` aliases `test-native-scene`. Direct legacy object targets are
unsupported; common objects are built in the selected output directory.
`clean` preserves retained artifacts and recommends a fresh `BUILD_DIR`.

Copy the example settings and People MQTT configuration before starting the runner. The raw stream service must already be running and reachable at its configured host and port.

For Linux, the Makefile selects the installed `opencv4` pkg-config module when `opencv5` is not available.

Common outputs are under `.build-check/native-compositor-windows/` or
`.build-check/native-compositor-linux/`, rather than replacing retained root
binaries. Use the executables from that build directory and set the existing
model/configuration environment overrides to the reviewed root files. An
explicit relative `BUILD_DIR` selects a separate output directory. The
[common build guide](native-compositor/README.md) covers manifests and tests.

## Runtime configuration

The runner defaults settings, topics, and People MQTT configuration to files beside itself. Each path can be overridden:

```sh
VIDEO_COMPOSER_SETTINGS=/path/to/settings.conf
VIDEO_COMPOSER_TOPICS=/path/to/topics.conf
VIDEO_COMPOSER_PEOPLE_MQTT_CONFIG=/path/to/people-mqtt.conf
```

The raw input defaults to `127.0.0.1:8090`; set `VIDEO_COMPOSER_RAW_HOST` and `VIDEO_COMPOSER_RAW_PORT` to use another host or port. Output binding and port are set with `overlay_bind_address` and `overlay_port` in `settings.conf` (example defaults: `0.0.0.0` and `8095`).

Worker executable and model paths can be overridden independently:

```sh
VIDEO_COMPOSER_SCENE_WORKER=/path/to/fastscnn-scene
VIDEO_COMPOSER_PEOPLE_WORKER=/path/to/nanodet-people
VIDEO_COMPOSER_SCENE_MODEL=/path/to/fastscnn.onnx
VIDEO_COMPOSER_PEOPLE_MODEL=/path/to/nanodet-plus-m_416.onnx
```

Model input dimensions are configurable with `VIDEO_COMPOSER_SCENE_INPUT_WIDTH` / `VIDEO_COMPOSER_SCENE_INPUT_HEIGHT` and `VIDEO_COMPOSER_PEOPLE_INPUT_WIDTH` / `VIDEO_COMPOSER_PEOPLE_INPUT_HEIGHT`. Defaults match the bundled models: 960×540 for Fast-SCNN and 416×416 for NanoDet. ONNX weights have fixed input shapes, so a different size requires a model exported for that size.

MQTT defaults to `127.0.0.1:1883`. Configure it with `VIDEO_COMPOSER_MQTT_HOST`, `VIDEO_COMPOSER_MQTT_PORT`, `VIDEO_COMPOSER_MQTT_USERNAME`, and `VIDEO_COMPOSER_MQTT_PASSWORD`. Alternatively, point `VIDEO_COMPOSER_MQTT_CONFIG` to an existing Home Assistant MQTT JSON config. Keep credentials in a protected service environment, not in this source folder.
