# Source effects, alert presets, and interactive URL sources

Status: approved by the user in this chat on 2026-12-11 America/Phoenix, including the interaction scene-lock behavior; implementation-plan updates requested. Implementation execution and deployment are not authorized by that request.

## Relationship to the existing design

Extends [the approved Stream Composer design](2026-12-08-stream-composer-design.md). Retain its selected GStreamer backend, C/C++ coordination, optional workers, native Windows/Linux core, and independent source lifecycle. Browser capture and input adapters remain platform capabilities requiring qualification; encodedpi is the first browser acceptance target.

The user now requests interactive browser sources. This supersedes the earlier display-only browser scope and the exclusion of interactive dashboard control. The revised implementation plans implement this addendum alongside the retained baseline.

Keep the running encodedpi system operating until a replacement is tested. Linux builds belong on Skynet. Remote installation, runtime profiles, test services, MQTT publications, audible output, and production cutover require their applicable operation/target authorization. This addendum creates no such side effects.

## Confirmed requirements

- Motion tracking, people detection, and terrain segmentation are optional effects attached to any render input source by stable source ID.
- Settings and MQTT control each effect. Detection and visible overlays have independent switches.
- Motion and/or people alerts can activate composition presets, bring the relevant source forward, and optionally produce an audible notification.
- A render source may be a URL: a browser-rendered webpage or a supported media stream. The Home Assistant dashboard is one ordinary browser source.
- Browser sources support clicking, scrolling, and typing through the compositor interface. The user's affirmative reply is interpreted as requesting this interaction.

## Approaches and retained selection

The earlier design considered extending the OpenCV/JPEG compositor, adopting a GStreamer backend, and using a browser kiosk as the compositor. The user selected GStreamer with existing optional workers. Carry that decision forward: browser engines supply source surfaces and accept source-specific input; they do not own the composition or alert policy. Existing Overlay Studio behavior and presets inform the control experience, while source effects and event arbitration belong to the shared coordinator.

## Source model and persistence

Every source has a stable ID, kind, connection/session state, native dimensions, and epoch. Source references remain stable across scene changes and URL edits; replacing content increments the epoch and invalidates old analysis, cached labels, pending input, and alert activity for the previous content. Preserve detector settings but clear incompatible calibration and require recalibration when source geometry changes.

URI media sources use explicit backend selection where needed. HTTP(S) pages use the browser renderer; supported media schemes use the media backend. Auto detection is a convenience with a manual browser/media choice, since some URLs are ambiguous. Preserve full paths and normal navigation. Report unsupported protocols, codecs, page features, and login-needed state per source; do not promise that every arbitrary resource is playable.

Persistent source definitions, effect settings, composition presets, and alert rules belong to one versioned composition configuration owned by one coordinator. UI and MQTT use the same validated command path and persistence routine; workers never rewrite the file. Save operator configuration edits, while transient detections, temporary focus, sound playback, and input events remain runtime state. Keep browser profiles, cookies, passwords, and credentials in protected state outside Git and public status exports.

For browser sources, retain the profile across scene changes and restarts. Do not share a profile with guest casting sessions. Source URL navigation does not grant access to unrelated local files or arbitrary operating-system schemes. URLs and redirects use the normal browser/network policy; no certificate bypass or browser sandbox disablement.

## Per-source effects

Each source can independently configure motion enable/sensitivity/regions, people enable/confidence/regions, and terrain enable/change sensitivity/minimum light. Sampling rates and resource limits remain separate from output frame rate. A source can analyze without drawing overlays or triggering composition changes. Each effect can be disabled without disabling the source.

Effects consume clean source frames before composition, text, and other effects. Monitoring continues while the source is hidden so it can raise an alert. Define a bounded monitoring rate; do not suspend enabled alert analysis merely because no placement is visible. Multiple placements of the same source share analysis and source-relative results. The current four-camera DVR input can decode once and expose four logical crops with their own IDs and effects.

Results carry source ID, epoch, sampled-frame identity/time, and geometry. Reject stale results on reconnect/replacement. Source movement, scaling, clipping, or preset changes cannot alter detector identity, thresholds, or distance calibration. One bounded worker scheduler prevents a slow model or source from stalling other sources or display. Terrain caches remain in RAM; NanoDet owns transient people detection. Existing inference/person-suppression and preprocessing gaps must be resolved or explicitly qualified during implementation validation.

## Alerts, presets, and audio

Rules select source IDs, detector condition, activation delay, quiet/hold period, preset ID, priority, optional sound ID, and sound cooldown. Motion and people conditions support either, both, motion-only, and people-only. Both means their held states overlap on the same source, not necessarily the same sampled frame. Region restrictions are source-relative.

On a qualifying event, activate the chosen preset with its triggering source binding. A preset defines fullscreen, PiP, enlargement, or z-order changes, so the operator chooses presentation per rule rather than one global focus style. Renew the alert while its condition is active. After the quiet period, remove that request and evaluate current requests again; restore a still-valid manual/base scene rather than a stale scene snapshot.

Approved defaults: highest priority wins; equal priorities use the latest alert transition, not every detection sample; a competing alert must satisfy its configured delay to prevent flicker. Repeated activity extends hold time without replaying sound during cooldown. Manual scene lock blocks automatic preset changes while allowing alert text and configured sound. Disable/removal/disconnection of a source clears its detector states and releases its active alert requests. Unavailable is distinct from an observed clear state in status.

Sounds are configured assets, played once per eligible alert edge through the selected audio route with bounded volume and optional program-audio ducking. Video preview over MJPEG has no sound; actual display/audio and combined AV outputs require separate validation. Testing starts muted with synthetic inputs and isolated control topics.

## Browser interaction

The composer control interface has explicit Layout and Interact modes. Layout mode edits placement; Interact mode targets the selected browser source. Trusted operator controls can focus, click/touch, scroll, send keyboard/text input, navigate, reload, and return/back. Guest share and passive preview access do not grant browser interaction. A browser source supports interaction where its platform adapter advertises the capability.

Pointer input selects the visible browser placement using z-order and clipping, then maps output coordinates through contain/cover/crop transforms into its browser viewport. Reject clicks on letterboxing or outside the visible source. Browser input targets its page surface, not the operating-system desktop. Keyboard focus belongs to one source and controlling session; changing source, reconnecting, or closing interaction clears pressed keys/buttons and pending input. Text/IME entry must be supported through an explicit text-entry path rather than assuming all input is physical key events.

Approved default: entering Interact mode locks automatic scene changes for that operator's active interaction, while alerts still show text and may sound. Exiting interaction releases that lock and re-evaluates current alerts. Alert arrival cannot redirect keystrokes to a newly foregrounded page. Multiple viewers remain passive; one operator holds the input session at a time. Disconnect/timeouts release control and stuck input state. Permission to control a page does not bypass that page's own authentication or grant broader compositor administration.

MJPEG itself carries no input. Local touch/mouse and browser-based remote controls use the same source-addressed input API, with authorization and coordinate transforms. The browser renderer must support continuous rendering, persistent sessions, and injected input; periodic screenshots alone are insufficient. The chosen browser engine remains a measured adapter decision, including interaction, before implementation commits to it.

## Concrete example

The four DVR crops remain visible in the normal grid. Enable people analysis on the rear crop and motion analysis on the passenger crop, independently of their visible contours/boxes. A rear-person rule selects a Rear alert preset that enlarges that source and plays one chime. A higher-priority passenger-motion alert can select its own preset. Once alerts clear, the active base preset returns. A dashboard URL can occupy another preset; its source, browser session, and effects remain stable when it moves into PiP or fullscreen. While the operator types into that page in Interact mode, alerts do not steal keyboard focus.

## Acceptance evidence required

- Independently enable effects on two sources through settings and isolated MQTT; save/restart restores settings, while transient alerts and focus locks do not persist as configuration.
- Hidden-source detections can activate a preset. Moving/duplicating a source preserves source identity and does not multiply inference or generate motion from its own overlays.
- Synthetic motion/people transitions verify either/both conditions, activation delay, quiet period, priority, equal-priority ordering, cooldown, source loss, manual lock, and correct restoration.
- Browser fixture proves live updates, normal login persistence, click, scroll, keyboard and text input, and continued rendering while another source is foregrounded.
- Coordinate tests cover contain/cover, crop, resize, letterboxing, overlapping layers, and a source moving between presets. No click or keystroke is delivered to the wrong source or epoch.
- Two viewers and competing operator sessions verify exclusive input ownership, permissions, disconnect cleanup, and alert arrival while typing.
- Browser/model/broker/source failures leave the canvas and unrelated sources advancing. Tests do not capture the final display recursively.
- Synthetic audio verifies one chime per cooldown and duck/restore; authorized hardware acceptance separately verifies actual audible routing.
- Record exact source, model, dependency, build, and runtime identities. Test the candidate in isolation and obtain separately authorized cutover after acceptance.

## Builder decisions and execution boundary

Implementation planning chooses concrete schema/API names, worker scheduling bounds, backend-specific browser input plumbing, and test fixtures within these contracts. Start from the retained GStreamer direction and reuse verified existing source/effect/preset logic where appropriate. The user approved this addendum, including the interaction-lock policy and per-rule preset presentation. The revised implementation plan requires review before execution; actual runtime operations retain their separate authorization boundaries.
