# Common native compositor

This directory is the maintained source for both Windows and Linux native
compositors. Build both platforms from this exact tree and retain its
`source-inputs.json` with each artifact. Historical trees under `.build-check/`
are provenance inputs and finished build records, not editable platform forks.
All root build/check targets now delegate here through a single recursive make.
Duplicate root sources, duplicate tests and unused scene compatibility wrappers
have been removed. Terrain tests call the active terrain-mapper API directly.
The [migration record](../docs/native-migration.md) describes preserved behavior.

The common implementation retains Linux's frame/overlay condition dispatch,
capture-epoch and clean-source freshness checks, demand-only analytics encodes,
loopback analytics/control protections, and terrain-profile worker demand and
cancellation. Both platforms use the same renderer and bounded PNG/JPEG codec.
Windows uses a small settings-control adapter and an owned timer leaf.

With `VIDEO_COMPOSER_TARGET_FPS` unset, Linux remains source driven without an
artificial presentation cap. Windows caps rendering and display delivery at
30 FPS. An explicit integer from 1 through 60 sets an upper cap on either
platform. Invalid values retain the platform default. Raw camera and clean
analytics consumers retain source/freshness semantics. Idle frames are not
duplicated. Overlay edits independently wake rendering, so a 30 FPS Studio
source can advance over a slower raw camera. Inference cadence remains separate.
Windows timers have finite waits, thread ownership and cleanup; no global timer
resolution setting changes.
Idle stream readers also observe readable TCP EOF with an explicit nonblocking,
one-byte read, so a normal FIN releases its viewer slot without another frame.

Completely opaque bitmaps cache a BGR representation for exact ROI copies when
layer opacity is one. Partial alpha, fractional opacity and text retain the
existing blend paths. The additional cache is bounded by the eight-overlay
capacity, at approximately 6 MiB per full-size opaque image. Profile zero can
return an independent copy of a fully decoded, conventional baseline YCbCr JPEG
up to 4 MiB, with or without a JFIF APP0 segment. EXIF/ICC/Adobe metadata, comments, unsupported JFIF versions, unusual
layouts, progressive images, incomplete/trailing streams and larger inputs keep
the prior decode/re-encode behavior. Other profiles retain their annotation path.

## Module map

| Directory | Responsibility |
| --- | --- |
| [core](core/) | Main loop, worker dispatch, HTTP handlers and frame pacing |
| [sources](sources/) | Raw MJPEG client and shared frame interface |
| [rendering](rendering/) | OpenCV pixel operations, JPEG profiles and overlays |
| [workers/motion](workers/motion/) | Motion daemon, settings and detector status |
| [workers/people](workers/people/) | NanoDet worker and distance estimator |
| [workers/terrain](workers/terrain/) | Fast-SCNN worker, redraw policy and scene cache |
| [sensors](sensors/) | GPS caption and freshness handling |
| [integrations/mqtt](integrations/mqtt/) | Broker client, topic groups and discovery |
| [platform/windows](platform/windows/) | Windows control and file replacement adapters |
| [tests](tests/) | Native fixtures and Python runtime checks |
| [tools](tools/) | Source manifest generation and verification |

Use paths relative to this directory for cross-module includes, such as
`#include "sources/video_input.h"`. Keep adjacent headers with their implementation.
Object and dependency files mirror the module paths under `BUILD_DIR`.
Executables remain directly in `BUILD_DIR`. Choose a fresh directory when
switching between flat and modular source layouts.

## Build

Windows builds use the existing MSYS2 UCRT64 toolchain and packages. From the
repository root in that shell:

```sh
export PATH=/ucrt64/bin:/usr/bin:$PATH
make -C native-compositor -f Makefile.video-compositor -j2 all check
```

From the repository root, `make -f Makefile.video-compositor -j2 all check` is
equivalent. Both paths interpret relative `BUILD_DIR` from this directory and
forward command-line flags unchanged. Compatibility aliases are `motion-tracker`
for `encodedpi-motion-tracker`, `check-settings` for `test-settings`, and
`native-scene` for `test-native-scene`. `clean` deliberately preserves retained
artifacts; use a fresh output directory. Root object/file targets cannot compile
the legacy copies through implicit make rules.

Linux builds use the same command with the configured native or cross compiler.
For encodedpi targets, use the authorized Skynet toolchain/build workflow.
Nothing in this directory installs packages, downloads dependencies, deploys,
or starts a live service. Native OpenCV 4 and 5 are selected through pkg-config;
the geometry library is linked only for OpenCV 5.

Objects, dependency files and executables go to
`.build-check/native-compositor-windows/` or
`.build-check/native-compositor-linux/` outside this tree. A relative
`BUILD_DIR=../.build-check/<new-build-name>` selects another retained build.
Sources are never copied into mutable build directories. All four executable
targets are available: `security-video-native`, `encodedpi-motion-tracker`
(`motion-tracker` alias), `fastscnn-scene`, and `nanodet-people`.

The build verifies the source manifest before compiling. After an intentional
source/test/recipe change, review it and explicitly run:

```sh
python3 native-compositor/tools/source_manifest.py --write
```

Keep the resulting common tree SHA-256 in both platform build records. Compiler,
ABI, system libraries, flags and output hashes are separate artifact identities.

## Checks

`make ... check` runs portable rate, scene, settings persistence, renderer/profile,
and GLib loopback dispatch fixtures. These use synthetic pixels and temporary
settings, with no broker or real camera. Windows settings tests cover atomic
replacement, non-ASCII paths and a locked target preserving its original bytes.
The two Windows settings writers share a 250 ms bounded atomic-replace retry
for sharing/lock violations only. Brief readers can finish; persistent locks
and other errors preserve the original file and still report failure.
An access-denied replacement is retried only when an exact-destination,
non-mutating DELETE-access probe specifically confirms a sharing/lock violation.
Read-only targets and unrelated permission failures receive one attempt.
Motion and people quadrant sensitivity zero remains an explicit disabled state
through settings persistence, MQTT parsing and native pixel/model workers.
The motion worker also clears a recent one-second detection hold on the next
sample after a quadrant is disabled, preserving legacy behavior. A two-frame
owned-worker test checks both immediate disable and the enabled hold control.
The migrated distance-estimator assertions run as `test-person-distance` in `check`.
The portable HTTP suite also covers all eight profile masks, invalid queries,
Host rejection and the shared eight-stream budget with normal-close release.
The Linux baseline's nonzero thresholds and Pillow-trained detector preprocessing,
including its rotating distant crop, remain the common implementation.

The owned HTTP integration fixture requires the project's existing Pillow and
a compiled binary:

```sh
NATIVE_COMPOSITOR_BINARY="$PWD/.build-check/native-compositor-windows/security-video-native.exe" \
  python3 native-compositor/tests/test_native_runtime.py
```

On Linux, use the Linux binary path without `.exe`. This fixture starts only an
owned loopback camera/compositor, disables inference and MQTT, and checks codec
negotiation, PNG alpha, overlay-triggered cadence, explicit caps, protected local
endpoints and stale analytics. Successful Linux motion-control forwarding needs
its separate daemon and is intentionally outside that isolated HTTP fixture.

Retained Linux-specific `test-frame-dispatch`, `test-terrain-demand` and
`test-security-limits` targets exercise Linux sockets and child lifecycle.
Cross-compiled tests must run on the intended target under the coordinator's
authorization; a cross build alone does not prove target execution or model
accuracy. Native model workers are built here, but synthetic compositor checks
do not validate their ONNX models. The actual retained-model pipe smoke runs with:

```sh
NATIVE_COMPOSITOR_BIN_DIR="$PWD/.build-check/native-compositor-windows" \
  python3 native-compositor/tests/test_worker_pipes.py
```

Use the Linux build directory on Linux. The smoke test points to the repository's
existing ONNX weights and submits two valid synthetic JPEGs containing DOS EOF,
CR, LF and NUL bytes. It validates protocol boundaries and real inference output,
not detection accuracy on camera scenes. Out-of-tree model-worker invocations
must set `VIDEO_COMPOSER_PEOPLE_MODEL` and `VIDEO_COMPOSER_SCENE_MODEL` to the
reviewed existing weights, or package them under the binary directory's `models/`.
No model download, installation or live worker-path change is part of this build.

## Local RGB8 annotation profiles

`GET /analytics?overlays=N&format=rgb8-v1` selects the same annotation profile
`N=0..7` as the JPEG endpoint. It keeps the existing loopback peer and single
configured Host requirement. JPEG and RGB subscriptions share the eight-viewer
profile budget, but have separate demand and latest-frame storage. Inherited
`/analytics` semantics and existing JPEG requests are unchanged.

An RGB response proves `X-Overlay-Profiles: 1`, advertises
`X-Overlay-Profile-Formats: jpeg,rgb8-v1`, and identifies
`X-Overlay-Frame-Format: rgb8-v1`. Each multipart part has type
`application/x-overlay-rgb8`, exactly 6,220,800 bytes, width 1920, height 1080 and
stride 5760 in `X-Width`, `X-Height` and `X-Stride`. Pixels are tightly packed,
top-down RGB8. Consumers must validate the complete contract and bound reads.

RGB-only demand avoids the intermediate profile JPEG85 encode. Its pixels match
the native annotated image before JPEG encoding; they intentionally retain more
fidelity than decoding that JPEG85. This does not change final display encoding
parameters, audio, inference settings or requested annotations. A full stream
requires about 155.5 MB/s at 25 FPS, so end-to-end CPU, memory, bandwidth and
fresh-output checks are required before activation.

The adapter retains capture epochs/timestamps, source-age checks and independent
caller-owned buffers. The server clears stored RGB frames when demand ends or
capture is lost. `rgb_profile_mask`, `rgb_profile_frames` and
`rgb_profile_bytes` in `/people-status` describe requested/generated RGB work;
the latter counters include redraws with unchanged capture timestamps and are
not delivered FPS or wire bandwidth. HTTP suppresses duplicate timestamps.

`check` includes `test-rgb-profile-pixels` and `test-rgb-profiles-http`. These
cover all eight pre-JPEG annotation pictures, zero profile JPEG encodes for
RGB-only demand, simultaneous JPEG/RGB output, allocation independence, invalid
inputs, framing, strict queries, Host checks, shared admission, first-frame
freshness, typed demand and disconnect cleanup. The pixel fixture also offers
`--benchmark-json` for an owned moving-frame JPEG/RGB comparison.

The preceding source lineage and Windows build evidence live in
`../.build-check/native-compositor-portable-s3-windows/provenance.json` for this
reconciliation. This migration changes build entry points and source checks only;
deployment and live activation are separate operations.
