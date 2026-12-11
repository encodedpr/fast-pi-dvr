"""Smoke real retained ONNX models through owned binary pipes on either OS."""
import io
import json
import math
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
import zlib

from PIL import Image

ROOT=Path(__file__).resolve().parents[2]
PLATFORM='windows' if os.name=='nt' else 'linux'
BIN=Path(os.environ.get('NATIVE_COMPOSITOR_BIN_DIR',str(ROOT/'.build-check'/('native-compositor-'+PLATFORM)))).resolve()
SUFFIX='.exe' if os.name=='nt' else ''


def binary_jpeg():
    output=io.BytesIO();Image.new('RGB',(1920,1080),(90,120,150)).save(output,format='JPEG',quality=85)
    data=output.getvalue()
    # A valid JPEG comment deliberately contains DOS EOF, CR, LF and NUL.
    result=data[:2]+b'\xff\xfe\x00\x08\x1a\x0a\x0d\x00\x1a\x0a'+data[2:]
    with Image.open(io.BytesIO(result)) as image:
        assert image.size==(1920,1080);image.load()
    return result


class ModelPipeTests(unittest.TestCase):
    def execute(self,name,model,packets):
        binary=BIN/(name+SUFFIX)
        self.assertTrue(binary.is_file(),'Build the common native workers first')
        with tempfile.TemporaryDirectory(prefix='native-worker-test-') as folder:
            settings=Path(folder)/'settings.conf'
            settings.write_text('person_sensitivity_q1=5\nperson_sensitivity_q2=0\n'
                                'person_sensitivity_q3=0\nperson_sensitivity_q4=0\n')
            env={k:v for k,v in os.environ.items() if not k.startswith('VIDEO_COMPOSER_')}
            env['VIDEO_COMPOSER_SETTINGS']=str(settings)
            env['VIDEO_COMPOSER_PEOPLE_MODEL' if name=='nanodet-people' else 'VIDEO_COMPOSER_SCENE_MODEL']=str(ROOT/'models'/model)
            if os.name=='nt':env['PATH']=r'C:\msys64\ucrt64\bin'+os.pathsep+env.get('PATH','')
            options={'creationflags':subprocess.CREATE_NO_WINDOW} if os.name=='nt' else {}
            result=subprocess.run([str(binary)],input=packets,stdout=subprocess.PIPE,stderr=subprocess.PIPE,
                                  cwd=folder,env=env,timeout=60,**options)
            self.assertEqual(result.returncode,0,'Owned worker failed: '+result.stderr.decode(errors='replace')[-1500:])
            return result.stdout

    def test_nanodet_real_model_accepts_two_control_byte_jpegs(self):
        jpeg=binary_jpeg();packet=struct.pack('>I',len(jpeg))+jpeg
        output=self.execute('nanodet-people','nanodet-plus-m_416.onnx',packet*2)
        rows=output.splitlines();self.assertEqual(len(rows),2)
        for row in rows:
            boxes=json.loads(row);self.assertIsInstance(boxes,list);self.assertLessEqual(len(boxes),400)
            for box in boxes:
                self.assertEqual(len(box),5)
                self.assertTrue(all(isinstance(v,(int,float)) and math.isfinite(v) and 0<=v<=1 for v in box))

    def test_fastscnn_real_model_preserves_two_binary_compressed_maps(self):
        jpeg=binary_jpeg();packet=struct.pack('>I',len(jpeg))+b'\x01'+jpeg
        output=self.execute('fastscnn-scene','fastscnn.onnx',packet*2)
        for _ in range(2):
            self.assertGreaterEqual(len(output),4)
            size=struct.unpack('>I',output[:4])[0];self.assertLessEqual(size,3*1024*1024)
            self.assertGreaterEqual(len(output),4+size)
            labels=zlib.decompress(output[4:4+size]);output=output[4+size:]
            self.assertEqual(len(labels),4*960*540)
            self.assertLess(max(labels),65)
            self.assertTrue(any(labels[:960*540]),'Selected scene quadrant should be inferred')
            self.assertFalse(any(labels[960*540:]),'Unselected quadrants remain untouched')
        self.assertEqual(output,b'')


if __name__=='__main__':unittest.main(verbosity=2)
