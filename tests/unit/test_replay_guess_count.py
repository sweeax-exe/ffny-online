"""scripts/replay-guess-count.py (build 117) on a made-up recording: the counts it prints for the old and new rule."""
import gzip
import importlib.util
import math
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / 'scripts/replay-guess-count.py'
spec = importlib.util.spec_from_file_location('replay_guess_count', SCRIPT)
rgc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(rgc)


def entry(held=0, edge=0, lx=0.0, ly=0.0, rx=0.0, ry=0.0):
    return struct.pack('<II4fII', held, edge, lx, ly, rx, ry, 0, 0)


def at(deg, m=0.95):        # degrees clockwise from up
    return m * math.sin(math.radians(deg)), m * math.cos(math.radians(deg))


def test_classes():
    assert [rgc.left_class(*at(d)) for d in (0, 45, 90, 135, 180, 225, 270, 315)] == [1, 2, 3, 4, 5, 6, 7, 8]
    assert rgc.left_class(*at(22.5)) == -1 and rgc.left_class(*at(90, 0.3)) == 0
    assert [rgc.right_class(*at(d)) for d in (0, 90, 180, 270)] == [4, 5, 6, 7]
    assert rgc.right_class(0.0, 0.0) == 8 and rgc.right_class(0.0, -0.0) == -1
    assert rgc.same(entry(0, 0, *at(88)), entry(0, 0, *at(93, 0.8)))
    assert not rgc.same(entry(0, 0, *at(88)), entry(0, 0, *at(120)))
    assert not rgc.same(entry(1), entry(2))


def test_counts(tmp_path):
    # 1200 steps: the stick moves a little on every step, one press of 8 steps every 100
    rec = bytearray(b'FFNYREC1 {}\n')
    for s in range(3, 1203):
        press = s % 100 < 8
        e = entry(0x10 if press else 0, 0x10 if s % 100 == 0 else 0, *at(90 + (s % 7) - 3))
        rec += b'S' + struct.pack('<IBII', s * 16, 1, 0xABCD, s) + e
        if s % 60 == 0:
            rec += b'C' + bytes(9) + b'F' + bytes(9)
    rec += b'L' + struct.pack('<IBB', 1, 1, 3) + b'bye'
    f = tmp_path / 'a.ffr.gz'
    f.write_bytes(gzip.compress(bytes(rec)))
    out = subprocess.run([sys.executable, str(SCRIPT), '--late', '2', str(f)], capture_output=True, text=True, check=True).stdout
    old, new = [line for line in out.splitlines() if line.startswith('late 2')]
    wrong = [float(x.split(' wrong')[0].split(', ')[-1]) for x in (old, new)]
    assert wrong[0] > 0.45                          # each re-run guesses anew, and the stick has moved again
    assert 0.018 < wrong[1] < 0.022                 # press and release only
    assert '1 player-matches' in out and '1 of them with a stick' in out
