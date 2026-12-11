# Stream Composer design draft

Status: design approved by the user on 2026-12-08 America/Phoenix; implementation planning authorized. Deployment is not authorized.
The user selected a GStreamer media backend with existing optional workers and accepted the design as the planning baseline, including its proposed defaults and explicit feasibility gates.
Additional user constraint: keep the current setup on encodedpi running until the replacement is tested. The implementation plan must preserve that constraint through validation and a separately authorized cutover.

Approved scope update: [source effects, alert presets, and interactive URL sources](2026-12-11-source-effects-and-interactive-urls-design.md), approved on 2026-12-11, extends this baseline. Its generic webpage sources and operator interaction supersede the display-only browser scope below. Historical runtime observations remain dated evidence, not the current deployed state.

## Intent and decisions

Make one configurable display from video streams, a Home Assistant dashboard, and shared media. Motion detection, people detection, segmentation, and MQTT are optional capabilities. Displaying useful content must not depend on any analysis worker or broker being available.

User requirements:

- Accept diverse stream inputs and compose them into configurable layouts and output dimensions.
- Support picture-in-picture, alert text and sound, and event-driven focus changes.
- Receive content from iPhone, Android, and Chrome clients on the network.
- A local share page is acceptable initially for Android and Chrome; appearing in their built-in Google Cast device lists is not required initially.
- Display/render an actual Home Assistant dashboard too.
- Use GStreamer for media and retain existing optional analysis workers.

Proposed name: **Stream Composer**, with `stream-composer` as a future repository/binary name. This repository has no recording, retention, seek, or playback subsystem. Renaming the GitHub repository, installed binaries, systemd units, and existing HA entities is a separate migration, not part of writing this design.

## Current evidence

Read-only investigation on 2026-12-08 America/Phoenix, completed around 2026-12-09 05:32 UTC. The Windows timezone and client timezone agreed on America/Phoenix. Local source HEAD was `a587fa6d3fd6f6f44721f61f5cde4315e0cedc06`, with seven pre-existing modified files. No runtime settings, services, accounts, packages, or remote files were changed.

### Local change review

The diff adds `0 = disabled` per quadrant for motion and people detection. The change reaches MQTT discovery bounds, command validation, settings readers/persistence, motion masking, motion hold clearing, and people inference skipping. No confirmed correctness or security regression was found through static review. `git diff --check` passed, with Git line-ending conversion notices only.

The same diff independently changes NanoDet preprocessing from aspect-preserving letterboxing to direct stretching of a 960x540 source view into the 416x416 model input. X/Y box reprojection changes consistently. Model compatibility and detection accuracy remain unverified: no bundled preprocessing specification, representative before/after inference results, or tests cover that change. The only tracked assertion test covers person distance, not these changes. No build or behavioral execution was performed.

### Running encodedpi

- Raspberry Pi 5 Model B, approximately 8 GiB RAM, Debian 12, aarch64.
- `security-video-compositor.service` is active, with its runner starting `security-video-native` and `encodedpi-motion-tracker` from `/home/encoded/van-segmentation/overlay-local-v1`.
- The effective service drop-in points upstream at `http://192.168.2.1:8090/stream` and enables local raw serving. The same compositor process listens on Pi ports 8090 and 8095. Both returned MJPEG containing a 1920x1080 first JPEG during the check.
- `video_display_stream.service` is active. Its effective override uses `/usr/local/bin/security-display-source`, which starts ffplay against `http://127.0.0.1:8095` with `-volume 0`.
- Settings have motion tracking `enabled=off`, people detection off, segmentation off, and MQTT on. `/people-status` returned HTTP 200 with zero inference updates and no boxes. Its `frame_render_ms` was about 167 ms at one sample; this is an application timing metric, not measured camera-to-screen latency.
- `homeassistant-display.service` already exists but is inactive. It opens Firefox in kiosk mode at `http://127.0.0.1:8123/van-command/overview`. It conflicts with the camera display service, so the installed arrangement switches between them rather than composing them.
- The display stack includes labwc and Xwayland. A connected HDMI connector advertises 1920x1080 among its modes; its exact active refresh rate was not measured.
- GStreamer 1.22 and its basic/good/bad/libav packages are installed. Inspection found `compositor`, `textoverlay`, `audiomixer`, `rtspsrc`, `souphttpsrc`, `multipartdemux`, `jpegdec`, `hlsdemux`, `webrtcbin`, `appsrc`, `appsink`, and several display sinks. This proves element availability, not end-to-end operation.
- `glvideomixer`, `wpesrc`, and `pipewiresrc` were unavailable. `ximagesrc` was available, and Firefox was present. No browser rendering/capture pipeline, audio playback, or cast session was tested.

### Deployment provenance gap

The Pi's installed layout uses older source names such as `security_video.c`, `native_video.c`, and `nanodet_people.cpp`. The running compositor binary contains `VIDEO_COMPOSER_RAW_HOST`, `_PORT`, `_PATH`, and `_SERVE_RAW` markers that were absent from its adjacent source files during the bounded check. That nearby source tree is not sufficient evidence of how the current binary was built.

The running `/proc/2777/exe` SHA-256 matched the installed compositor file during this session:

`a6fddc198b92157f6196277844d1f4156e90a0903afb0964c0b70ccb61432890`

This identifies observed bytes, not a reproducible build or retained backup. No source-to-artifact provenance manifest was established. This checkout consumes an external raw service; it does not implement the deployed raw fanout. Replacing the running binary with a checkout build would therefore require an explicit raw-feed migration first.

## Approaches considered

1. Extend the existing OpenCV/JPEG compositor. It reuses the most drawing code, but makes this application responsible for more decoding, media clocks, audio synchronization, and cast integration. Suitable for modest-frame-rate monitoring; a poorer fit for the full requested media scope.
2. **GStreamer media backend, existing control logic and optional workers. Selected by the user.** It provides established media decoding, clocking, composition and audio building blocks. The application owns source identity, scenes, rules, configuration, and worker integration. Pi performance and browser integration still require evidence.
3. Browser kiosk compositor plus a media gateway. Convenient for web layouts and dashboards, but network camera decoding, autoplay/audio behavior, a native single-composite output, and cast adapters still need work. A browser remains a source renderer in the selected design rather than owning the whole compositor.

## Architecture

Keep C/C++, GLib's main loop and existing json-c conventions. Integrate GStreamer through its APIs; do not generate shell commands or user-supplied pipeline strings. This is a media backend change, not a plugin framework or rewrite of every analysis worker.

Platform contract, resolving the builder check against the existing project conventions: the new GStreamer core, scene/configuration model, common media inputs, audio/alert policy, and worker protocol must build and run on both Linux and native Windows/MSYS2 UCRT64. Keeping only an obsolete Windows target is insufficient. encodedpi is the first acceptance target for the platform-specific HA browser and AirPlay adapters; Windows parity for those adapters is not required for that first release and must be reported explicitly. Unsupported adapters return clear capability errors. Keep platform-specific display/browser/receiver code outside the shared core.

```mermaid
flowchart LR
    Streams[Configured media streams] --> Sources[Source sessions and clocks]
    HA[HA dashboard browser surface] --> Sources
    Sharing[Browser sharing / AirPlay adapters] --> Sources
    Sources --> Canvas[GStreamer scene composition]
    Sources --> Workers[Optional analysis workers]
    Workers --> Results[Source-relative overlays and events]
    Results --> Canvas
    Events[Manual controls / HA events / session events] --> Policy[Scene and alert policy]
    Policy --> Canvas
    Policy --> Audio[Audio selection and alert mixing]
    Sources --> Audio
    Canvas --> HDMI[Local display]
    Audio --> HDMI
    Canvas --> Preview[Compatibility MJPEG preview]
```

### Sources and geometry

Each source has a stable ID, a source type, its connection/session state, dimensions, timestamps, and an epoch incremented on reconnect/replacement. Scenes refer to source IDs rather than positional quadrant numbers.

Keep these separate:

1. Original source pixels and optional source crop.
2. Fixed model tensor dimensions and model-specific preprocessing.
3. Display rectangle, canvas dimensions, and fit/crop mapping.

The current router composite should initially be decoded once and exposed as four logical source crops. This preserves the existing upstream and q1-q4 camera identities without opening four identical upstream connections. New streams can be independent sources.

Initial media support is HTTP MJPEG and RTSP with negotiated installed decoders. HLS and additional URI/RTP sources follow through the same source boundary after per-protocol tests. URLs include their path; host/port-only configuration is insufficient. Unsupported protocols/codecs produce a source error, not a claim that every URL is playable. Auth/TLS handling must preserve normal validation and keep credentials out of status/config exports.

Use bounded per-source queues and timestamps. Reconnect a failed input independently; an unavailable tile must not freeze other sources or the canvas. Preserve the useful latest-frame/epoch behavior from the existing compositor, while using media presentation timestamps and a shared clock for synchronized audio/video. An optional worker samples clean source frames; it never receives another worker's rendered output.

### Canvas and scenes

One canvas has explicit width, height, frame rate, and background. A scene is a list of source rectangles with x/y, width/height, z-order, and contain/cover fit. Grid, focus, and PiP are scene presets using that same model. Preserve aspect ratio by default; deliberate crop is explicit.

Output dimensions are configurable within validated resource limits. Start performance qualification at the existing 1920x1080 display size. A 30 fps display is a proposed target for qualification, not an observed capability, and slow cameras do not gain new frames by increasing canvas fps. Do not assume GPU composition: the basic compositor was available, while `glvideomixer` was not.

HDMI is the initial authoritative audio/video output. Keep port 8095 as a compatibility MJPEG preview where required, with its existing audio-free nature explicit. A synchronized remote audio/video output is a later deliverable, not something obtained by adding sound to MJPEG. Preserve the existing `/people-status` contract through a legacy q1-q4 mapping until consumers migrate.

### Home Assistant dashboard source

Load the actual configured dashboard URL in a browser renderer and feed its surface into the canvas, just like a video source. It can fill the screen, appear next to camera views, or remain visible behind a camera alert/PiP. Default analysis is disabled for browser and shared-media sources.

GStreamer's `wpesrc` is the preferred integration candidate because it renders web pages into audio/video streams directly, but it is not installed and HA frontend/session compatibility is untested. A bounded browser-source feasibility check must settle authentication persistence, rendering, reconnection, and resource use before committing to it. If it fails, evaluate capturing a dedicated browser surface on an isolated display; the installed Xwayland/Firefox/`ximagesrc` combination is only a candidate, not proof that hidden or covered windows can be captured reliably. Never capture the final composed desktop into itself.

Use a dedicated persistent browser profile and the normal HA login session. An existing suitable non-admin local display account can be used after verifying its access; creating users or changing HA authentication requires explicit authorization. Do not put bearer tokens into dashboard URLs, bypass HA login, or treat a hidden sidebar as permission enforcement. Profile/session storage belongs in protected application state, not the repository.

The first dashboard source is display-only within the composite. Mouse/touch/remote control routing is a distinct feature; viewing the MJPEG preview does not grant interactive HA access. Browser renderer failure yields a dashboard-unavailable tile and leaves cameras working. Existing mutually exclusive fullscreen services remain unchanged until cutover is separately authorized.

### Optional analysis and Home Assistant integration

Attach motion, NanoDet and Fast-SCNN by stable source ID. Results carry source ID, epoch, sampled-frame identity/time, and source-relative geometry. Reject old or reconnected-source results and transform overlays only at rendering time. Moving or enlarging a camera must not change its HA identity, detection counts, confidence threshold, or distance calibration.

Keep fixed ONNX tensor shapes independent of source or output size. The pending NanoDet stretch change must be compared with the model's intended preprocessing before being selected as the validated baseline. Keep existing RAM-only scene caching. No training or model replacement is needed merely to support different display layouts.

HA/MQTT can request a known scene, focus source, or alert through explicit bounded commands. Display remains available with MQTT disconnected and every worker disabled. An analysis process crash must not restart the display compositor merely because the legacy runner currently groups services together.

### Alerts, focus and audio

Use a small explicit event/action model: source/session or HA event -> show text, select scene/focus, optionally play a configured local sound -> expire/restore. Text and audio may work even without any analysis enabled.

Planning defaults: one active share session; a configured higher-priority alert can temporarily replace its focus while retaining its session; manual focus lock blocks automatic scene changes but allows alert text/sound. Otherwise, highest priority wins, equal priority uses the latest event, and cooldown suppresses repeat notifications. Expiry re-evaluates currently active requests so an ended cast is not restored.

Only the selected program source is audible by default. Alert sounds temporarily reduce its volume, then restore it; background cameras stay muted. A muted/silent input is valid. Microphone capture is never enabled merely by visiting the share page. Use an explicit output device and bounded volume settings during implementation and validate actual HDMI/audio hardware.

### LAN sharing and casting

Browser sharing is a real receiver/session path, not an arbitrary URL passed into the video decoder. The application needs a sender page, authenticated signaling, WebRTC negotiation and lifecycle management; `webrtcbin` being installed does not supply that application.

Initial compatibility contract:

| Client | Initial path | Explicit boundary |
| --- | --- | --- |
| Desktop Chrome | Local HTTPS share page, user-selected tab/window/screen over WebRTC | Screen/audio permissions and audio capture support vary by platform. |
| Android | Local share/control page with playable media URL handoff, plus supported browser-originated media streams | Do not promise whole-phone screen mirroring from a mobile browser. Native MediaProjection sender or native Cast compatibility would be additional work. |
| iPhone | AirPlay mirror/audio receiver adapter, with local page for control/media handoff | UxPlay is a candidate requiring installation and device testing; DRM-protected video is not generally available through it. |

The user accepted a local page initially instead of the native Android/Chrome Cast device list. This does not imply universal mobile browser screen-capture support. Start with one active sender and clear start/stop/expiry behavior. Native Google Cast compatibility remains a future feasibility item rather than a disguised browser sender.

The share page needs a trustworthy HTTPS origin for desktop screen capture, not a plain LAN IP over HTTP. Use local pairing/session authorization; share clients receive only approved media/session actions, never HA browser credentials or compositor administration. Advertising/discovery is optional convenience, not access control. Media URL handoff is authenticated, limited to supported media schemes, and subject to configured destination/redirect rules; it must not become an unrestricted request proxy. Cloud relays and off-network media transmission are not part of the initial LAN design.

An accepted share creates an ordinary source and emits session events. Disconnect or expiry removes that source and restores the scene selected by the active policy. Receiving media and executing arbitrary sender-supplied commands are separate boundaries.

## Configuration and scope of changes

Use a separate versioned JSON composition file, building on json-c, initially separate from legacy `settings.conf`. `motion_tracker.c:215` writes a fixed field list and does so on startup and MQTT changes; appending layout/source keys there would lose them.

The composition file owns output settings, sources/crops, browser source references, scenes, limited alert rules, and enabled receiving adapters. Protected runtime state owns secrets, browser profiles, pairing state, and credentials. Legacy detector thresholds stay where existing readers expect them until a deliberate migration. One module owns parsing/validation of the new schema; workers do not rewrite it.

Validate dimensions, pixel/memory budgets, frame rates, source IDs, crop/rectangle bounds, URL schemes, timeouts, event priorities, text length, and allowed control actions. Reject invalid reloads as a whole and keep the last valid configuration. Reload supported scene/source settings without restarting unaffected sources; output-device/codec changes may use a controlled backend reconfiguration with an explicit status response.

The implementation reaches capture/input handling, `video_composer.c`, OpenCV pixel/overlay adapters, worker protocols and geometry, terrain state, distance calibration boundaries, MQTT/status compatibility, the Makefile, example config, documentation, and tests. Installed service units, display selection, raw fanout, browser profile, TLS, receiver discovery and runtime dependencies are separate deployment artifacts needing provenance and explicit target authorization.

## Delivery sequence and verification

1. Establish the deployed raw-fanout source/artifact boundary and a retained rollback artifact before any replacement. Keep existing services running during design and local development.
2. Build the GStreamer composition core with all analysis and MQTT off: existing four-view source crops, a second independent source, explicit canvas size, grid/focus/PiP, and independent failure/reconnect behavior. Preserve compatibility outputs needed by existing users.
3. Qualify the HA browser source and add it to the same scenes. Decide its renderer from measured compatibility, not plugin availability alone.
4. Add text/sound/focus policy and selected-source audio, followed by browser sharing and the iPhone receiver adapter. Qualify actual iPhone/Android/Chrome devices against the compatibility table.
5. Reattach optional analysis with source-relative results and legacy HA identity mapping. Do not block useful display delivery on segmentation performance.

Before implementation, turn each slice into a bounded plan with behavioral Red before Green where feasible. Minimum meaningful checks: legacy grid/crop mapping; portrait/non-16:9 fit; invalid reload preserves the old scene; one failed source/browser/worker does not stop other content; overlays map correctly after focus/PiP; stale results are rejected; HA IDs and distance calibration stay stable; alert priority/cooldown/expiry and manual lock; cast disconnect restoration; browser auth persistence without secret exposure; audio selection/duck/restore; unauthorized session/control rejection.

Linux builds target Skynet per project instructions. Do not silently use the Pi or PIONEER14 as fallback build hosts, install compiler stacks on the Pi, fetch/clone source, or download new runtimes without the applicable authorization. Preserve existing native MSYS2 UCRT64 support and validate that target separately if the new dependencies are included there. A successful Linux build alone does not prove Windows compatibility.

Qualify Pi performance using representative live inputs and the actual dashboard, recording sustained output fps, dropped frames, per-source age, added render latency, A/V sync, CPU, memory and temperature with analysis off and on. Establish supported source-count/resolution/fps combinations from measurements. Preserve clean input frames and bounded queues under overload. Element enumeration and a single timing sample are insufficient performance tests.

Before any authorized installation, record source HEAD and local inputs, build host/toolchain, target architecture, dependency versions, output hashes, predecessor identity, actual validation, rollback retrieval path, and selected versus observed-running version. Keep finished artifacts and small runtime/provenance files on the Pi; do not remove existing trees/caches/backups as part of this work.

## Scope limits and remaining calls

This design excludes DVR recording/retention/playback, universal codecs/protocols, a general plugin/rule engine, multiple concurrent casters, remote interactive HA control, and universal native Google Cast emulation. They can be separate requests if needed.

This design is approved as the planning baseline. Review the resulting implementation plan before implementation. The builder chooses source-file organization, detailed API names, exact supported buffer/caps limits and test-harness mechanics within these contracts. The browser renderer and performance envelope are feasibility gates with measured outcomes, not silent substitutions for the requested features.

## Technical references

- [GStreamer compositor](https://gstreamer.freedesktop.org/documentation/compositor/index.html): source placement, scaling, alpha and z-order.
- [GStreamer audiomixer](https://gstreamer.freedesktop.org/documentation/audiomixer/audiomixer.html): synchronized audio mixing and per-input volume/mute.
- [GStreamer textoverlay](https://gstreamer.freedesktop.org/documentation/pango/textoverlay.html): text rendering.
- [GStreamer wpesrc](https://gstreamer.freedesktop.org/documentation/wpe/wpesrc.html): browser page audio/video source; not available on the inspected Pi.
- [GStreamer ximagesrc](https://gstreamer.freedesktop.org/documentation/ximagesrc/): X display/window capture; not an offscreen-browser guarantee.
- [UxPlay](https://github.com/FDH2/UxPlay): AirPlay mirror/audio and forwarding adapters, with documented protected-video limitations.
- [Google Cast overview](https://developers.google.com/cast/docs/overview): receiver applications and supported platforms.
- [MDN getDisplayMedia](https://developer.mozilla.org/en-US/docs/Web/API/MediaDevices/getDisplayMedia): secure contexts, user permission, browser/audio support.
- [HA authentication](https://www.home-assistant.io/docs/authentication/) and [user configuration](https://www.home-assistant.io/docs/configuration/user-configuration/): normal login and dedicated display account/session management.
