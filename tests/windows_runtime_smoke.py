"""Exercise native Windows binaries using synthetic local video and MQTT disabled.

Run after building with MSYS2 UCRT64: python tests/windows_runtime_smoke.py
Requires the already installed Pillow package to generate and validate JPEGs.
All settings, logs, and the result stay below .build-check; no live services are used.
"""

from __future__ import annotations

import argparse
import hashlib
import http.client
import io
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import threading
import time
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from PIL import Image, ImageDraw


ROOT = Path(__file__).resolve().parents[1]
MAX_LOG_BYTES = 1024 * 1024
BINARIES = ('security-video-native.exe', 'encodedpi-motion-tracker.exe',
            'nanodet-people.exe', 'fastscnn-scene.exe')


def synthetic_jpeg() -> bytes:
    image = Image.new("RGB", (1920, 1080), (160, 160, 160))
    draw = ImageDraw.Draw(image)
    for quadrant, color in enumerate(((180, 130, 100), (100, 160, 190),
                                       (190, 180, 120), (140, 120, 180))):
        x, y = (quadrant % 2) * 960, (quadrant // 2) * 540
        draw.rectangle((x, y, x + 959, y + 539), fill=color)
        draw.rectangle((x + 100, y + 100, x + 600, y + 400),
                       fill=(220, 220, 220), outline=(40, 40, 40), width=8)
        draw.text((x + 130, y + 140), f"SYNTHETIC WINDOWS TEST Q{quadrant + 1}",
                  fill=(30, 30, 30))
    output = io.BytesIO()
    image.save(output, format="JPEG", quality=85)
    return output.getvalue()


def free_loopback_port() -> int:
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        return int(listener.getsockname()[1])


def stop_owned_process(process: subprocess.Popen[bytes]) -> None:
    if process.poll() is None:
        # The compositor owns its two worker children; stop only this launched tree.
        result = subprocess.run(
            ["taskkill", "/PID", str(process.pid), "/T", "/F"],
            capture_output=True, timeout=15, creationflags=subprocess.CREATE_NO_WINDOW,
        )
        if result.returncode and process.poll() is None:
            raise RuntimeError(f"could not stop owned process tree {process.pid}")
    process.wait(timeout=10)


def get_status(port: int) -> dict:
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=2)
    try:
        connection.request("GET", "/people-status")
        response = connection.getresponse()
        if response.status != 200:
            raise RuntimeError(f"status endpoint returned HTTP {response.status}")
        return json.loads(response.read(4096))
    finally:
        connection.close()


def rendered_jpeg(port: int) -> bytes:
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
    try:
        connection.request("GET", "/")
        response = connection.getresponse()
        if response.status != 200 or "multipart/x-mixed-replace" not in response.getheader(
            "Content-Type", ""
        ):
            raise RuntimeError("rendered output is not an HTTP MJPEG stream")
        headers = bytearray()
        while not headers.endswith(b"\r\n\r\n"):
            byte = response.read(1)
            if not byte or len(headers) > 2048:
                raise RuntimeError("missing or oversized MJPEG frame headers")
            headers.extend(byte)
        size = next((int(line.split(b":", 1)[1].strip())
                     for line in bytes(headers).split(b"\r\n")
                     if line.lower().startswith(b"content-length:")), 0)
        if not 0 < size < 12 * 1024 * 1024:
            raise RuntimeError("invalid rendered JPEG size")
        jpeg = response.read(size)
        if len(jpeg) != size or not jpeg.startswith(b"\xff\xd8"):
            raise RuntimeError("truncated or invalid rendered JPEG")
        with Image.open(io.BytesIO(jpeg)) as image:
            image.load()
            if image.size != (1920, 1080):
                raise RuntimeError(f"unexpected rendered geometry: {image.size}")
        return jpeg
    finally:
        connection.close()


def run(timeout: float, output: Path, ucrt_bin: Path, bin_dir: Path) -> dict:
    # Validate before starting the owned server so a missing build leaks nothing.
    for name in BINARIES:
        if not (bin_dir / name).is_file():
            raise RuntimeError(f"missing common binary: {bin_dir / name}; build all first")
    output.mkdir(parents=True, exist_ok=False)
    jpeg = synthetic_jpeg()
    shutdown = threading.Event()
    served = {"connections": 0, "frames": 0}
    served_lock = threading.Lock()

    class RawHandler(BaseHTTPRequestHandler):
        def log_message(self, *_args: object) -> None:
            pass

        def do_GET(self) -> None:
            self.connection.settimeout(3)
            self.send_response(200)
            self.send_header("Content-Type", "multipart/x-mixed-replace; boundary=frame")
            self.end_headers()
            with served_lock:
                served["connections"] += 1
            try:
                while not shutdown.is_set():
                    self.wfile.write(
                        b"--frame\r\nContent-Type: image/jpeg\r\nContent-Length: "
                        + str(len(jpeg)).encode("ascii") + b"\r\n\r\n" + jpeg + b"\r\n"
                    )
                    self.wfile.flush()
                    with served_lock:
                        served["frames"] += 1
                    shutdown.wait(0.1)
            except (BrokenPipeError, ConnectionResetError, TimeoutError, OSError):
                pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), RawHandler)
    server.daemon_threads = True
    serving = threading.Thread(target=server.serve_forever, daemon=True)
    serving.start()
    overlay_port = free_loopback_port()
    settings_path = output / "settings.conf"
    settings = (ROOT / "examples" / "settings.conf.example").read_text(encoding="utf-8")
    changes = {
        "mqtt_enabled": "off", "segmentation_enabled": "on",
        "person_tracker_enabled": "on", "overlay_bind_address": "127.0.0.1",
        "overlay_port": str(overlay_port),
    }
    settings_path.write_text("\n".join(
        f"{line.split('=', 1)[0]}={changes[line.split('=', 1)[0]]}"
        if "=" in line and line.split("=", 1)[0] in changes else line
        for line in settings.splitlines()
    ) + "\n", encoding="utf-8")
    env = {key: value for key, value in os.environ.items()
           if not key.startswith("VIDEO_COMPOSER_")}
    env.update({
        "PATH": str(ucrt_bin) + os.pathsep + env.get("PATH", ""),
        "VIDEO_COMPOSER_SETTINGS": str(settings_path),
        "VIDEO_COMPOSER_RAW_HOST": "127.0.0.1",
        "VIDEO_COMPOSER_RAW_PORT": str(server.server_address[1]),
        "VIDEO_COMPOSER_PEOPLE_WORKER": str(bin_dir / "nanodet-people.exe"),
        "VIDEO_COMPOSER_SCENE_WORKER": str(bin_dir / "fastscnn-scene.exe"),
        "VIDEO_COMPOSER_TOPICS": str(ROOT / "topics.conf"),
        "VIDEO_COMPOSER_PEOPLE_MODEL": str(ROOT / "models/nanodet-plus-m_416.onnx"),
        "VIDEO_COMPOSER_SCENE_MODEL": str(ROOT / "models/fastscnn.onnx"),
    })
    processes: list[subprocess.Popen[bytes]] = []
    logs = []
    result = {"passed": False, "mqtt_enabled": False,
              "fixture": "synthetic 1920x1080 four-quadrant JPEG",
              "started_utc": datetime.now(timezone.utc).isoformat(),
              "binary_directory": str(bin_dir),
              "artifacts": {name: hashlib.sha256((bin_dir / name).read_bytes()).hexdigest()
                            for name in BINARIES}}

    def launch(name: str, log_name: str) -> subprocess.Popen[bytes]:
        log = (output / log_name).open("wb")
        logs.append(log)
        process = subprocess.Popen([str(bin_dir / name)], cwd=output, env=env,
                                   stdin=subprocess.DEVNULL, stdout=log, stderr=log,
                                   creationflags=subprocess.CREATE_NO_WINDOW)
        processes.append(process)
        return process

    def assert_running() -> None:
        for process in processes:
            if process.poll() is not None:
                raise RuntimeError(f"owned process {process.pid} exited early: {process.returncode}")
        for log in logs:
            if Path(log.name).stat().st_size > MAX_LOG_BYTES:
                raise RuntimeError(f"application log exceeded {MAX_LOG_BYTES} bytes")

    try:
        launch("security-video-native.exe", "compositor.log")
        tracker = launch("encodedpi-motion-tracker.exe", "tracker-first.log")
        # Both starts must rewrite an existing destination successfully.
        time.sleep(2)
        assert_running()
        stop_owned_process(tracker)
        processes.remove(tracker)
        launch("encodedpi-motion-tracker.exe", "tracker-restart.log")
        time.sleep(2)
        assert_running()
        for name in ("tracker-first.log", "tracker-restart.log"):
            if b"MQTT disabled by settings.conf" not in (output / name).read_bytes():
                raise RuntimeError(f"{name}: tracker did not reach MQTT-disabled runtime")
        if (output / "settings.conf.tmp").exists():
            raise RuntimeError("temporary settings file remained after tracker startup")
        result["tracker_existing_settings_start_and_restart"] = True
        deadline = time.monotonic() + timeout
        latest = {}
        while time.monotonic() < deadline:
            assert_running()
            try:
                latest = get_status(overlay_port)
            except (OSError, http.client.HTTPException):
                time.sleep(0.25)
                continue
            if (latest.get("updates", 0) >= 2 and latest.get("scene_updates", 0) >= 1
                    and latest.get("rendered_update", 0) >= 1):
                break
            time.sleep(0.25)
        else:
            raise RuntimeError(f"timed out waiting for AI and render updates: {latest}")
        rendered = rendered_jpeg(overlay_port)
        (output / "rendered.jpg").write_bytes(rendered)
        result.update({"passed": True, "status": latest,
                       "rendered_jpeg_bytes": len(rendered), "rendered_geometry": [1920, 1080],
                       "raw_stream": dict(served)})
        return result
    except Exception as error:
        result["error"] = f"{type(error).__name__}: {error}"
        raise
    finally:
        cleanup_errors = []
        for process in reversed(processes):
            try:
                stop_owned_process(process)
            except (RuntimeError, subprocess.TimeoutExpired) as error:
                cleanup_errors.append(str(error))
        shutdown.set()
        server.shutdown()
        server.server_close()
        serving.join(timeout=3)
        for log in logs:
            log.close()
        result["cleanup_errors"] = cleanup_errors
        result["finished_utc"] = datetime.now(timezone.utc).isoformat()
        if cleanup_errors:
            result["passed"] = False
        (output / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
        if cleanup_errors:
            raise RuntimeError("; ".join(cleanup_errors))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--timeout", type=float, default=120,
                        help="maximum seconds to wait for actual inference/render updates")
    parser.add_argument("--output", type=Path,
                        default=ROOT / ".build-check" / (
                            "windows-runtime-" + datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S%fZ")
                        ))
    parser.add_argument("--ucrt-bin", type=Path, default=Path("C:/msys64/ucrt64/bin"))
    parser.add_argument("--bin-dir", type=Path, default=Path(os.environ.get(
        'NATIVE_COMPOSITOR_BIN_DIR', str(ROOT / '.build-check/native-compositor-windows'))),
                        help="common build output directory; never uses root legacy binaries")
    args = parser.parse_args()
    if sys.platform != "win32":
        parser.error("this smoke test must run on native Windows Python")
    if not 0 < args.timeout <= 300:
        parser.error("--timeout must be greater than zero and at most 300")
    output = args.output.resolve()
    try:
        result = run(args.timeout, output, args.ucrt_bin.resolve(), args.bin_dir.resolve())
    except Exception as error:
        print(f"FAIL: {error}\nEvidence: {output}", file=sys.stderr)
        return 1
    print(json.dumps(result, indent=2))
    print(f"Evidence: {output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
