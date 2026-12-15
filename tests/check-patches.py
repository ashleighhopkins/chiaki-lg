"""Check that fresh upstream sources and the deployed build agree on patched files."""
from pathlib import Path
import io
import os
import re
import subprocess
import tarfile
import tempfile

root = Path(__file__).resolve().parents[1]
ng = Path(os.getenv('CHIAKI_SOURCE_DIR', root/'build-webos/ng')).resolve()
names = ['takion-v20','couch','auto-hdr','internet']
patches = [root/'patches'/f'chiaki-ng-{name}.patch' for name in names]
with tempfile.TemporaryDirectory() as temp:
    raw = subprocess.check_output(['git','-C',str(ng),'archive','HEAD','lib'])
    with tarfile.open(fileobj=io.BytesIO(raw)) as files:
        files.extractall(temp,filter='data')
    for patch in patches:
        subprocess.run(['git','apply','--no-index','--whitespace=nowarn',str(patch)],cwd=temp,check=True)
    for patch in patches[1:]:
        subprocess.run(['git','apply','--no-index','--reverse','--check',str(patch)],cwd=temp,check=True)
        for rel in re.findall(r'^\+\+\+ b/(.*)$',patch.read_text(),re.M):
            assert (ng/rel).read_bytes()==(Path(temp)/rel).read_bytes(),rel
print('PASS clean application and library source comparison')
