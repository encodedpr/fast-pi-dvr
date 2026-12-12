"""One portable native executable, owned loopback camera/settings, no real devices."""
from contextlib import ExitStack, contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import base64
import hashlib
import http.client
import io
import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import threading
import time
import unittest

from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
PLATFORM = 'windows' if os.name == 'nt' else 'linux'
BINARY = Path(os.environ.get('NATIVE_COMPOSITOR_BINARY', str(
    ROOT/'.build-check'/('native-compositor-'+PLATFORM)/
    ('security-video-native'+('.exe' if os.name == 'nt' else ''))))).resolve()
MEASUREMENTS = []


def encoded(image, kind='JPEG', **options):
    output = io.BytesIO()
    image.save(output, format=kind, **options)
    return output.getvalue()


class Runtime:
    def __init__(self, input_fps=60, target=None, bare_baseline=False):
        self.input_fps, self.target = input_fps, target
        self.bare_baseline = bare_baseline
        self.stopped, self.publishing = threading.Event(), threading.Event()
        self.publishing.set()

    def __enter__(self):
        if not BINARY.is_file():
            raise AssertionError('Build the common source or set NATIVE_COMPOSITOR_BINARY')
        self.temporary = tempfile.TemporaryDirectory(prefix='native-common-test-')
        self.folder = Path(self.temporary.name)
        jpeg = encoded(Image.new('RGB', (1920, 1080), 'white'), quality=85,
                       **({'subsampling':1} if self.bare_baseline else {}))
        if self.bare_baseline:
            assert jpeg[2:4] == b'\xff\xe0'
            end = 4+int.from_bytes(jpeg[4:6], 'big')
            jpeg = jpeg[:2]+jpeg[end:]
        self.raw_jpeg = jpeg
        packet = (b'--frame\r\nContent-Type: image/jpeg\r\nContent-Length: '+
                  str(len(jpeg)).encode()+b'\r\n\r\n'+jpeg+b'\r\n')
        owner = self
        class Raw(BaseHTTPRequestHandler):
            def log_message(self, *_args): pass
            def do_GET(self):
                self.send_response(200)
                self.send_header('Content-Type', 'multipart/x-mixed-replace; boundary=frame')
                self.end_headers()
                deadline = time.monotonic()
                try:
                    while not owner.stopped.is_set():
                        if owner.publishing.is_set():
                            self.wfile.write(packet);self.wfile.flush()
                        deadline += 1/owner.input_fps
                        owner.stopped.wait(max(0, deadline-time.monotonic()))
                except OSError: pass
        self.raw = ThreadingHTTPServer(('127.0.0.1', 0), Raw)
        self.raw.daemon_threads = True
        self.raw_thread = threading.Thread(target=self.raw.serve_forever, daemon=True)
        self.raw_thread.start()
        with socket.socket() as listener:
            listener.bind(('127.0.0.1', 0));self.port = listener.getsockname()[1]
        self.settings = self.folder/'settings.conf'
        self.settings.write_text('mqtt_enabled=off\nenabled=off\nmotion_overlay_enabled=off\n'
            'person_tracker_enabled=off\nsegmentation_enabled=off\n'
            'overlay_bind_address=127.0.0.1\noverlay_port='+str(self.port)+'\n')
        env = {key:value for key,value in os.environ.items() if not key.startswith('VIDEO_COMPOSER_')}
        env.update(VIDEO_COMPOSER_SETTINGS=str(self.settings), VIDEO_COMPOSER_RAW_HOST='127.0.0.1',
                   VIDEO_COMPOSER_RAW_PORT=str(self.raw.server_port))
        if self.target is not None: env['VIDEO_COMPOSER_TARGET_FPS'] = str(self.target)
        if os.name == 'nt': env['PATH'] = r'C:\msys64\ucrt64\bin'+os.pathsep+env.get('PATH', '')
        self.log = (self.folder/'native.log').open('wb')
        options = {'creationflags':subprocess.CREATE_NO_WINDOW} if os.name == 'nt' else {}
        self.process = subprocess.Popen([str(BINARY)], cwd=self.folder, env=env,
            stdin=subprocess.DEVNULL, stdout=self.log, stderr=self.log, **options)
        deadline = time.monotonic()+8
        try:
            while time.monotonic()<deadline:
                if self.process.poll() is not None: raise AssertionError('Owned compositor exited during startup')
                try:
                    if self.api('GET', '/overlay')[0] == 200: return self
                except OSError: pass
                time.sleep(.03)
            raise AssertionError('Owned compositor did not listen')
        except BaseException:
            self.__exit__(None, None, None)
            raise

    def __exit__(self, *_args):
        if self.process.poll() is None:
            self.process.terminate()
            try: self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill();self.process.wait(timeout=2)
        self.stopped.set();self.raw.shutdown();self.raw.server_close()
        self.raw_thread.join(timeout=2);self.log.close();self.temporary.cleanup()

    def api(self, method, path, body=None, headers=None):
        connection = http.client.HTTPConnection('127.0.0.1', self.port, timeout=4)
        try:
            fields = {} if body is None else {'Content-Type':'application/json'}
            fields.update(headers or {})
            connection.request(method, path, None if body is None else json.dumps(body), fields)
            response = connection.getresponse()
            data = response.read(1024*1024)
            return response.status, json.loads(data) if data else None, response.getheader('X-Overlay-Image-Codecs')
        finally: connection.close()

    @contextmanager
    def response(self, path, headers=None):
        connection = http.client.HTTPConnection('127.0.0.1', self.port, timeout=4)
        response = None
        try:
            connection.request('GET', path, headers=headers or {})
            response = connection.getresponse()
            yield response
        finally:
            if response is not None: response.close()
            connection.close()

    def status(self, path, headers=None):
        # Successful MJPEG bodies never finish; inspect headers without reading them.
        with self.response(path, headers) as response:
            return response.status, dict(response.getheaders())

    @contextmanager
    def frames(self, path='/'):
        with self.response(path) as response:
            if response.status != 200: raise AssertionError('Expected owned stream HTTP200, got '+str(response.status))
            def read():
                for _ in range(64):
                    line = response.readline(1024)
                    if not line: raise AssertionError('Owned stream ended before a frame')
                    if line.startswith(b'Content-Length:'):
                        size = int(line.split(b':')[1]);break
                else: raise AssertionError('Missing bounded MJPEG length')
                if not 0<size<=8*1024*1024 or response.readline(1024)!=b'\r\n':
                    raise AssertionError('Invalid owned MJPEG header')
                data = response.read(size)
                if len(data)!=size: raise AssertionError('Partial owned frame')
                return data
            yield read

    def pixel(self, path, at):
        with self.frames(path) as read, Image.open(io.BytesIO(read())) as image:
            return image.convert('RGB').getpixel(at)


class NativeRuntimeTests(unittest.TestCase):
    def test_unfinished_native_base_endpoint_is_disabled_by_default(self):
        with Runtime() as runtime:
            self.assertEqual(runtime.api('GET', '/studio-base')[0], 404)

    def test_bare_422_baseline_profile_preserves_owned_jpeg_bytes(self):
        with Runtime(input_fps=20,bare_baseline=True) as runtime:
            sof=runtime.raw_jpeg.index(b'\xff\xc0')
            self.assertEqual([runtime.raw_jpeg[sof+i] for i in (10,13,16)],[1,2,3])
            self.assertEqual([runtime.raw_jpeg[sof+i] for i in (11,14,17)],[33,17,17])
            with runtime.frames('/analytics?overlays=0') as read:
                frame=read()
            self.assertEqual(hashlib.sha256(frame).hexdigest(),hashlib.sha256(runtime.raw_jpeg).hexdigest())

    def test_controls_dynamic_host_and_codec_negotiation(self):
        with Runtime(input_fps=10) as runtime:
            before = runtime.settings.read_bytes()
            self.assertEqual(runtime.api('GET','/overlay')[2], 'png,jpeg')
            self.assertEqual(runtime.api('POST','/controls',{'id':'motion_contours','enabled':'true'})[0],400)
            self.assertEqual(runtime.settings.read_bytes(),before)
            self.assertEqual(runtime.api('GET','/controls',headers={'Host':'outside.invalid'})[0],403)
            self.assertEqual(runtime.api('GET','/analytics',headers={'Host':'outside.invalid'})[0],403)
            if os.name == 'nt':
                # Linux forwards successful controls to its separately owned
                # motion daemon; this isolated fixture never contacts that daemon.
                status, controls, _ = runtime.api('GET','/controls')
                self.assertEqual(status,200)
                self.assertEqual(controls,{'motion_contours':False,'terrain_overlay':False,'person_overlay':False})
                self.assertEqual(runtime.api('POST','/controls',{'id':'motion_contours','enabled':True})[0],200)
                self.assertIn('motion_overlay_enabled=on',runtime.settings.read_text())
                self.assertIn('mqtt_enabled=off',runtime.settings.read_text())
                self.assertEqual(runtime.api('POST','/controls',{'id':'motion_contours','enabled':False})[0],200)
                self.assertFalse(runtime.api('GET','/controls')[1]['motion_contours'])
                self.assertIn('motion_overlay_enabled=off',runtime.settings.read_text())
                self.assertIn('mqtt_enabled=off',runtime.settings.read_text())

    def test_all_bounded_profiles_advertise_support_without_settings_changes(self):
        with Runtime(input_fps=20) as runtime:
            self.assertGreater(min(runtime.pixel('/analytics',(100,100))),220)
            before = runtime.settings.read_bytes()
            for profile in range(8):
                with self.subTest(profile=profile):
                    status, headers = runtime.status('/analytics?overlays='+str(profile))
                    self.assertEqual(status,200)
                    self.assertEqual(headers.get('X-Overlay-Profiles'),'1')
                    self.assertIn('multipart/x-mixed-replace',headers.get('Content-Type',''))
            self.assertEqual(runtime.settings.read_bytes(),before)

    def test_bad_profile_requests_are_rejected_without_settings_changes(self):
        with Runtime(input_fps=20) as runtime:
            before = runtime.settings.read_bytes()
            for query in ('overlays=', 'overlays=-1', 'overlays=8', 'overlays=00',
                          'overlays=1&extra=x', 'overlays=1&overlays=2', 'x=1', 'overlays=1x'):
                with self.subTest(query=query):
                    self.assertEqual(runtime.status('/analytics?'+query)[0],400)
            self.assertEqual(runtime.settings.read_bytes(),before)

    def test_profile_requires_loopback_host_without_settings_changes(self):
        with Runtime(input_fps=20) as runtime:
            before = runtime.settings.read_bytes()
            self.assertEqual(runtime.status('/analytics?overlays=0',{'Host':'external.invalid'})[0],403)
            self.assertEqual(runtime.settings.read_bytes(),before)

    def test_profiles_share_a_bounded_stream_budget_and_release_closed_slots(self):
        with Runtime(input_fps=20) as runtime:
            self.assertGreater(min(runtime.pixel('/analytics',(100,100))),220)
            with ExitStack() as streams:
                for _ in range(8):
                    response = streams.enter_context(runtime.response('/analytics?overlays=0'))
                    self.assertEqual(response.status,200)
                    self.assertEqual(response.getheader('X-Overlay-Profiles'),'1')
                self.assertEqual(runtime.status('/analytics?overlays=7')[0],503)
            deadline = time.monotonic()+5
            while time.monotonic()<deadline:
                if runtime.status('/analytics?overlays=0')[0] == 200: break
                time.sleep(.05)
            else: self.fail('Closed profile streams did not release their budget')

    def test_shared_jpeg_codec_and_png_alpha_keep_analytics_clean(self):
        with Runtime(input_fps=20) as runtime:
            jpeg = encoded(Image.new('RGB',(80,80),'red'),quality=90)
            payload = {'id':'common-fixture','x':0,'y':0,'jpeg':base64.b64encode(jpeg).decode()}
            self.assertEqual(runtime.api('POST','/overlay',payload)[0],200)
            self.assertEqual(runtime.api('POST','/overlay',payload|{'png':payload['jpeg']})[0],400)
            progressive = encoded(Image.new('RGB',(10,10)),progressive=True)
            self.assertEqual(runtime.api('POST','/overlay',payload|{'jpeg':base64.b64encode(progressive).decode()})[0],400)
            deadline=time.monotonic()+3
            while time.monotonic()<deadline:
                if runtime.pixel('/',(20,20))[0]>220 and runtime.pixel('/',(20,20))[1]<40: break
                time.sleep(.05)
            else: self.fail('Shared JPEG overlay did not appear')
            self.assertGreater(min(runtime.pixel('/analytics',(20,20))),220)
            png = encoded(Image.new('RGBA',(80,80),(255,0,0,128)),kind='PNG')
            self.assertEqual(runtime.api('POST','/overlay',{'id':'common-fixture','x':0,'y':0,
                'png':base64.b64encode(png).decode()})[0],200)
            deadline=time.monotonic()+3
            while time.monotonic()<deadline:
                pixel=runtime.pixel('/',(20,20))
                if pixel[0]>220 and 105<pixel[1]<150: break
                time.sleep(.05)
            else: self.fail('Shared PNG alpha changed')

    def test_explicit_rate_is_an_upper_cap(self):
        with Runtime(input_fps=60,target=12) as runtime, runtime.frames() as read:
            at=[];until=time.monotonic()+1.5
            while time.monotonic()<until: read();at.append(time.monotonic())
            fps=(len(at)-1)/(at[-1]-at[0])
            MEASUREMENTS.append({'case':'explicit12','fps':fps})
            self.assertGreater(fps,8);self.assertLess(fps,14)

    def test_overlay_edits_wake_rendering_above_ten_fps_input(self):
        with Runtime(input_fps=10) as runtime:
            stopped=threading.Event();errors=[]
            pictures=[base64.b64encode(encoded(Image.new('RGB',(100,100),color),quality=90)).decode()
                      for color in ('red','blue','green')]
            def update():
                index=0;deadline=time.monotonic()
                try:
                    while not stopped.is_set():
                        status=runtime.api('POST','/overlay',{'id':'moving','x':0,'y':0,'jpeg':pictures[index%3]})[0]
                        if status!=200: raise AssertionError('Owned overlay update failed')
                        index+=1;deadline+=1/30;stopped.wait(max(0,deadline-time.monotonic()))
                except Exception as error: errors.append(type(error).__name__)
            writer=threading.Thread(target=update);writer.start()
            try:
                at=[];changed=[];previous=None;until=time.monotonic()+2
                with runtime.frames() as read:
                    while time.monotonic()<until:
                        digest=hashlib.sha256(read()).digest();at.append(time.monotonic())
                        if digest!=previous: changed.append(at[-1]);previous=digest
                fps=(len(at)-1)/(at[-1]-at[0]);changes=(len(changed)-1)/(changed[-1]-changed[0])
                MEASUREMENTS.append({'case':'overlay30-input10','fps':fps,'changed_fps':changes})
                self.assertGreater(fps,20);self.assertGreater(changes,18)
                if os.name=='nt': self.assertLess(fps,33)
                self.assertFalse(errors)
            finally: stopped.set();writer.join(timeout=5)

    def test_stale_camera_cannot_repopulate_clean_analytics(self):
        with Runtime(input_fps=15) as runtime:
            self.assertGreater(min(runtime.pixel('/analytics',(100,100))),220)
            runtime.publishing.clear();time.sleep(3.2)
            self.assertEqual(runtime.api('GET','/analytics')[0],503)
            runtime.publishing.set()


if __name__=='__main__':
    result=unittest.main(exit=False,verbosity=2)
    print('Owned native measurements: '+json.dumps(MEASUREMENTS),flush=True)
    raise SystemExit(not result.result.wasSuccessful())
