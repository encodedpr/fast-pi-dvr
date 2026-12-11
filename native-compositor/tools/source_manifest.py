"""Identify and verify the one maintained native source tree on either platform."""
import argparse
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT/'source-inputs.json'


def snapshot():
    rows = []
    for path in sorted(ROOT.rglob('*'), key=lambda item:item.relative_to(ROOT).as_posix()):
        if not path.is_file() or '__pycache__' in path.parts:
            continue
        if (path.suffix not in ('.c', '.cpp', '.h', '.py', '.md')
                and path.name not in ('Makefile.video-compositor', '.gitattributes', '.gitignore')):
            continue
        if path.is_symlink():
            raise ValueError('Native inputs must be files inside the maintained tree')
        data = path.read_bytes()
        rows.append({'path':path.relative_to(ROOT).as_posix(), 'bytes':len(data),
                     'sha256':hashlib.sha256(data).hexdigest()})
    identity = hashlib.sha256(''.join(row['path']+'\0'+row['sha256']+'\n' for row in rows).encode()).hexdigest()
    return {'format':1, 'algorithm':'sha256', 'tree_sha256':identity, 'files':rows}


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--write',action='store_true',help='Explicitly refresh the maintained source manifest')
    parser.add_argument('--check',action='store_true',help='Verify every declared source and detect added/removed inputs')
    options=parser.parse_args()
    current=snapshot()
    if options.write:
        MANIFEST.write_text(json.dumps(current,indent=2)+'\n',encoding='utf-8',newline='\n')
    else:
        try: retained=json.loads(MANIFEST.read_text(encoding='utf-8'))
        except (OSError,ValueError): raise SystemExit('Native source manifest is missing or invalid') from None
        if retained!=current:
            raise SystemExit('Native source differs from source-inputs.json; review changes and refresh the manifest')
    print('Common native source SHA-256: '+current['tree_sha256'])


if __name__=='__main__': main()
