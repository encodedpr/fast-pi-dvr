# Local Windows validation

From the repository directory in an MSYS2 UCRT64 terminal:

```bash
export PATH=/ucrt64/bin:/usr/bin:$PATH
make -B -f Makefile.video-compositor -j2 CXXFLAGS='-O2 -Wall -Wextra -Werror -std=c++17'
make -f Makefile.video-compositor check-settings
```

`check-settings` exercises the actual tracker's persistence functions without starting
MQTT or video workers. It checks initial creation, replacement of existing settings,
repeated startup saves, control updates, and preservation of the previous file and
active settings when a Windows reader prevents replacement. It also checks a
non-ASCII filename supported by the tested Windows system code page.

From native Windows Python with Pillow available, run:

```powershell
python tests/windows_runtime_smoke.py
```

The runtime test uses temporary settings with MQTT disabled, serves synthetic video
on an ephemeral loopback port, and starts the four native Windows executables. It
checks tracker startup and restart against existing settings, real NanoDet and
Fast-SCNN inference, and a decoded 1920x1080 output frame. It stops the process trees
it started and retains settings, logs, executable hashes, and a rendered frame in a
new `.build-check/windows-runtime-*` directory. The default inference deadline is
120 seconds; `--timeout` and `--ucrt-bin` can override the deadline and DLL directory.

The synthetic test establishes Windows execution and pipeline connectivity. It does
not measure detection accuracy, real camera behavior, sustained performance, or
Home Assistant/MQTT integration.

Build provenance and preceding local executable/object copies for the Windows
settings fix are recorded under `.build-check/windows-settings-20261211T095655Z/`.
