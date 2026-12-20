# SPDX-License-Identifier: AGPL-3.0-only
"""Developer-only reproducible Float32 fixture for the native GUI regression."""
import argparse
from dataclasses import asdict
import hashlib
import json
from pathlib import Path
import struct
import sys

# Resolve sibling modules from the fixture script even under -I.
if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    __package__ = 'lowband_mimo_generator'

import numpy as np
from .test_generator import fixture, settings
from .measurement import read_wav_bytes


def create(folder):
    folder=folder.resolve();folder.mkdir(parents=True,exist_ok=True)
    if any(folder.iterdir()):
        raise ValueError('Use an empty fixture directory.')
    config=fixture(folder,positions=1);config['positions'][0].update(split='train',enabled=True,timing_eligible=True,weight=1)
    for speaker in config['speakers']:speaker.update(enabled=True,as_input=True)
    for path in {folder / row['path'] for row in config['measurements']}:
        _, values=read_wav_bytes(path.read_bytes());values=np.asarray(values,dtype='<f4')
        channels=values.shape[1];data=values.tobytes()
        fmt=struct.pack('<HHIIHH',3,channels,48000,48000*channels*4,channels*4,32)
        path.write_bytes(b'RIFF'+struct.pack('<I',36+len(data))+b'WAVEfmt '+struct.pack('<I',16)+fmt+b'data'+struct.pack('<I',len(data))+data)
    for cell in config['measurements']:
        path=folder/cell['path'];cell['path']=str(path);cell.update(sha256=hashlib.sha256(path.read_bytes()).hexdigest(),crop_start_sample=0)
        cell.update(original_path=str(path),original_channel=cell['channel'],
                    original_sha256=hashlib.sha256(path.read_bytes()).hexdigest(),common_padding_samples=0)
    config['settings']=asdict(settings('fir'))
    recipe=dict(format='sparc.mimo.authoring.v1',domain='source',reference_confirmed=True,measurement=config)
    (folder/'recipe.json').write_text(json.dumps(recipe),encoding='utf-8')


if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('--output',type=Path,required=True)
    create(parser.parse_args().output)
