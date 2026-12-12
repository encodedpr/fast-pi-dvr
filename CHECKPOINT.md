# Encodedpi checkpoint before the DVR architecture rewrite

This checkpoint records the verified working installation, not the new web,
registry, or Docker architecture. The three component repositories use the same
checkpoint branch and tag. Native Linux builds belong on Skynet; encodedpi
receives finished artifacts.

Native-base, native RGB transport and asynchronous composition are disabled.
The original single-feed input stays selected. The standalone provider supports
four row-major 960x540 MJPEG feeds from one 1920x1080 upstream capture.

Use `git -c core.autocrlf=false archive <checkpoint-ref>` to extract exact source
bytes before rebuilding. This also avoids a host-wide automatic CRLF conversion.
Do not regenerate manifests to hide a mismatch. Native source verification is
`python -B native-compositor/tools/source_manifest.py --check`.
Studio's exact runtime inputs are in `checkpoints/deployed-studio-inputs.json`;
native inputs are in `native-compositor/source-inputs.json`.

The source contains two intentional CRLF files: native's test_studio_base_plan.cpp
and Studio's render_objects.py. Raw Git blobs retain their exact deployed bytes.
`git archive` avoids text-attribute conversions during restoration.

Private settings, credentials, playback handoffs, user scenes, recordings and
compiled binaries are excluded. Retained deployment artifacts and backups stay
in their original protected deployment locations; a source checkpoint alone is
not a backup of private installation state.
