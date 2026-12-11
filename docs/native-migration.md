# Common native build migration

All targets in the root `Makefile.video-compositor` now enter the maintained
`native-compositor/` tree in one recursive make invocation. Default builds,
individual workers, parallel multi-goal builds and checks share that path.
Root C/C++ files remain historical references; there is no compiler or linker
recipe, dependency graph, package discovery or implicit build fallback there.
No retained source, binary, build, model or deployment snapshot was deleted.

## Preserved behavior

- The legacy motion worker's immediate sensitivity-zero reset is merged into
  the common worker. The new synthetic two-frame regression observes atomics
  and MQTT publication before cleanup; its enabled-quadrant control preserves
  the one-second motion hold.
- The root distance estimator assertions are copied into common `check`.
  The distance implementation itself was already identical. Common settings
  tests already cover all original root cases and add disabled-quadrant cases.
- Common Windows binary pipes, atomic settings replacement and bounded
  sharing-only retries are retained, alongside Linux source-driven dispatch,
  freshness, terrain demand and detector preprocessing/rotating distant crop.
- MQTT topics, terrain/cache behavior and shared headers were compared. The
  common renderer retains the legacy API and adds profiles, captions, clean
  analytics, bounded JPEG reuse and Studio layers.
- Common person sensitivity defaults remain 5, retaining the Linux baseline;
  legacy unset defaults were 3. `settings.conf.example` explicitly sets 3,
  so installations using that configuration preserve their chosen values.

## Compatibility and safety

`motion-tracker` builds `encodedpi-motion-tracker`; `check-settings` runs
`test-settings`; the formerly invalid `native-scene` executable target now runs
`test-native-scene`. `clean` reports that retained outputs are preserved and
recommends a fresh `BUILD_DIR`. No automatic recursive cleanup was added.
Relative `BUILD_DIR` is interpreted from `native-compositor/` on both entry
points, matching the prior delegated compositor behavior. Command-line compiler,
linker, Python and output-directory overrides are forwarded unchanged.

The Windows runtime smoke selects a common binary directory, records its
actual executable hashes and launches common outputs only. Root predecessor
executables cannot accidentally satisfy that validation.

## Provenance and validation

The predecessor is Git commit `2bb4b5b911db951d92ebc5254837e36cba33484d`, with
native source tree SHA-256
`694dbd562110f002a559b6b034f22b5f13353deeece290cf5a96e1041135d44e`.
The new `native-compositor/source-inputs.json` identifies all maintained native
inputs. Root facade, smoke and documentation changes are identified by the Git
commit containing this record. Build-specific inputs, source identity, commands,
output hashes and validation logs are retained under
`.build-check/native-build-migration-windows/`.

The new native tree SHA-256 is
`708cd5ff30fd68a79d60e153e2ae50c63f0cbe78247ed16f674c336f1da0adff`
with 51 declared source/build/test inputs. Validation on PIONEER14:

- Behavioral Red observed against predecessor build routing and motion-disable
  behavior; all five facade regression methods then passed, including every
  compatibility goal, parallel multi-goal dispatch, unchanged options, retained
  artifacts and rejection of legacy object builds.
- Fresh root-entrypoint UCRT64 `all check check-settings native-scene` passed
  with `-Wall -Wextra -Werror`, building all four common executables. Common
  `check` ran 31 named GLib cases plus four standalone assertion programs.
- Six owned HTTP integration cases and both actual-model binary-pipe cases passed.
- Updated Windows runtime smoke passed using common executables only: tracker
  startup/restart, actual inference, a decoded 1920x1080 frame and no cleanup errors.
- Linux-only target routing passed a dry run. No Linux compile or target execution
  was performed for this local build-entrypoint migration.

The HTTP launch initially selected UCRT Python after a PATH override and lacked
Pillow; rerunning with the existing configured Python passed. No dependencies
were installed. The runtime logs also retain the installed optional GIO proxy
module warning; synthetic loopback operation and actual inference passed.
This change does not activate binaries or alter running services.
