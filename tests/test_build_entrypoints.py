"""Exercise the root build facade without compiling or touching retained builds."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
MAKE = shutil.which('make') or ('C:/msys64/usr/bin/make.exe' if os.name == 'nt' else 'make')
GOALS = ('all', 'security-video-native', 'encodedpi-motion-tracker', 'motion-tracker',
         'fastscnn-scene', 'nanodet-people', 'check', 'check-settings', 'native-scene',
         'test-person-distance', 'verify-source', 'clean')


class BuildEntrypointTests(unittest.TestCase):
    def test_native_build_plans_use_module_paths_on_both_platforms(self):
        # Walk the actual dependency graphs without running a compiler or tests.
        for platform, extra, expected in (
                ('Windows_NT', [], 'platform/windows/windows_controls.c'),
                ('Linux', ['test-frame-dispatch', 'test-terrain-demand', 'test-security-limits'],
                 'tests/test_frame_dispatch.c')):
            with self.subTest(platform=platform):
                plan = subprocess.run(
                    [MAKE, '-Bn', '-f', 'Makefile.video-compositor', 'all', 'check', *extra,
                     'OS='+platform, 'BUILD_DIR=../.build-check/layout-plan',
                     'OPENCV_MAJOR=4', 'PKG_CFLAGS=', 'PKG_LIBS='],
                    cwd=ROOT, env=self.environment, text=True, stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT, timeout=30)
                self.assertEqual(plan.returncode, 0, plan.stdout)
                for path in ('core/video_composer.c', 'sources/video_input.c',
                             'rendering/native_cv.cpp', 'sensors/gps_caption.c',
                             'workers/motion/motion_tracker.c', 'workers/people/person_finder.cpp',
                             'workers/terrain/terrain_scene.cpp', 'integrations/mqtt/mqtt.c',
                             'tests/test_native_scene.c', expected):
                    self.assertIn('"'+path+'"', plan.stdout, path)
                if platform == 'Linux':
                    self.assertNotIn('windows_controls.c', plan.stdout)

    def test_native_sources_have_one_maintained_location(self):
        retired = sorted(path.name for path in ROOT.iterdir()
                         if path.is_file() and path.suffix in ('.c', '.cpp', '.h'))
        self.assertEqual(retired, [], 'Root native sources duplicate native-compositor: '+str(retired))
        for relative in ('tests/test_settings.c', 'native-compositor/native_scene.c',
                         'native-compositor/native_scene.h'):
            self.assertFalse((ROOT/relative).exists(), relative+' is retired')

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='native build facade ')
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        shutil.copyfile(ROOT/'Makefile.video-compositor', self.root/'Makefile.video-compositor')
        self.common = self.root/'native-compositor'
        self.common.mkdir()
        (self.common/'Makefile.video-compositor').write_text(
            '$(file >>invocations.txt,goals=$(MAKECMDGOALS))\n'
            '$(file >>invocations.txt,CC=$(CC)|CXX=$(CXX)|CPPFLAGS=$(CPPFLAGS)|CFLAGS=$(CFLAGS)|CXXFLAGS=$(CXXFLAGS)|LDFLAGS=$(LDFLAGS)|LDLIBS=$(LDLIBS)|PYTHON=$(PYTHON)|BUILD_DIR=$(BUILD_DIR))\n'
            '.PHONY: '+ ' '.join(GOALS)+'\n'+ ' '.join(GOALS)+': ;\n',
            encoding='utf-8')
        self.environment = os.environ.copy()
        for key in ('MAKEFLAGS', 'MFLAGS', 'MAKEOVERRIDES', 'MAKELEVEL'):
            self.environment.pop(key, None)
        if os.name == 'nt':
            self.environment['PATH'] = 'C:/msys64/ucrt64/bin;C:/msys64/usr/bin;'+self.environment.get('PATH', '')

    def make(self, *arguments):
        return subprocess.run([MAKE, '--no-print-directory', '-f', 'Makefile.video-compositor',
                               *arguments], cwd=self.root, env=self.environment,
                              text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              timeout=20)

    def invocations(self):
        path = self.common/'invocations.txt'
        return path.read_text().splitlines() if path.exists() else []

    def test_default_and_each_compatibility_goal_delegate(self):
        for arguments in [(), *((goal,) for goal in GOALS)]:
            with self.subTest(arguments=arguments):
                path = self.common/'invocations.txt'
                if path.exists():
                    path.unlink()
                result = self.make(*arguments)
                self.assertEqual(result.returncode, 0, result.stdout)
                self.assertEqual(len(self.invocations()), 2, result.stdout)
                self.assertEqual(self.invocations()[0], 'goals='+(' '.join(arguments) or 'all'))

    def test_parallel_multi_goal_build_dispatches_once(self):
        result = self.make('-j4', 'all', 'check', 'check-settings')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertEqual(len(self.invocations()), 2, result.stdout)
        self.assertEqual(self.invocations()[0], 'goals=all check check-settings')

    def test_command_line_options_reach_common_build_unchanged(self):
        values = {'CC':'fixture-cc', 'CXX':'fixture-cxx', 'CPPFLAGS':'-DFIXTURE=1',
                  'CFLAGS':'-O1 -Werror', 'CXXFLAGS':'-O2 -Werror', 'LDFLAGS':'-Wl,fixture',
                  'LDLIBS':'-lfixture', 'PYTHON':'fixture-python', 'BUILD_DIR':'../.build-check/fixture'}
        result = self.make('all', *(key+'='+value for key,value in values.items()))
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertEqual(self.invocations()[1], '|'.join(key+'='+value for key,value in values.items()))

    def test_clean_preserves_existing_root_artifacts(self):
        paths = [self.root/name for name in ('motion_tracker.o', 'security-video-native',
                                            'motion-tracker', 'native-scene')]
        for path in paths:
            path.write_bytes(b'retained predecessor')
        result = self.make('clean')
        self.assertEqual(result.returncode, 0, result.stdout)
        for path in paths:
            self.assertTrue(path.exists(), str(path)+' was removed')
            self.assertEqual(path.read_bytes(), b'retained predecessor')

    def test_unknown_and_legacy_object_targets_cannot_compile_root_sources(self):
        for name in ('motion_tracker', 'video_composer'):
            (self.root/(name+'.c')).write_text('#error legacy source must not compile\n')
            # An existing object must not bypass the common build either.
            (self.root/(name+'.o')).write_bytes(b'retained predecessor')
        for goal in ('unknown-native-goal', 'motion_tracker.o', 'video_composer.o', 'video_composer'):
            with self.subTest(goal=goal):
                result = self.make(goal, 'CC=legacy-compiler-must-not-run')
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertNotIn('legacy-compiler-must-not-run ', result.stdout)
                self.assertIn('native-compositor', result.stdout)


if __name__ == '__main__':
    unittest.main()
