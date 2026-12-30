# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 sweeax-exe (FFNY Online)
"""A new fighter's own body animation for its entrance and its victory pose (``docs/research/fighter-motion.md``).

A fighter's entrance and victory pose are camera banks in ``assets/v2ta.viv``: ``CI_<code>.viv`` (the intro) and
``CE_<code>.viv`` (the extro, the victory pose), each with the body's animation (``CI_109A.o``: the tracks
``CI_109A_s``, the skeleton, and ``CI_109A_t``, the position), the face and hands (``_f.o``, ``_h.o``) and the
camera. A new fighter gets copies of its template's (``newfighter.model_banks``); here the body track of such a
copy is replaced by the creator's own.

A body track (``_s``) is a group record (type 15: duration in ticks at +0x0A, its curves after +0x0C) whose curves
write each bone's local rotation, a quaternion x, y, z, w, absolute (the same values as the skeleton's rest
rotations), at float 12 * bone + 4 of the pose. The game's own tracks are compressed (type 13: keys at chosen
ticks); an own track is written as one type 11 curve: every bone, one pose a tick, 16-bit steps between poses.

Own work only: a pack carries the creator's own poses (``MAGIC`` files), never animation from a game.
"""

import math
import struct
from array import array

from . import moveset

BONES = 94                      # the shared fighter skeleton
SCALARS = 4 * BONES
MAX_TICKS = 3600
MAX_FILE = 12 + 16 * BONES * (MAX_TICKS + 1)
MAGIC = b"FFNYMOT1"             # an own animation in a pack: magic, u16 bones, u16 poses, then poses x bones x 4 f32
KINDS = (("intro", "CI_", "Entrance"), ("victory", "CE_", "Victory pose"))


class MotionError(ValueError):
    """An animation that cannot be read or written; the text is for the creator."""


def _f32(values):
    return array("f", values)


def _f(x):
    return array("f", (x,))[0]


# -- reading the game's objects ------------------------------------------------------------------------------

class BodyBank(moveset.Bank):
    """One EAGL animation object (a camera bank's ``CI_109A.o``); records by name."""

    def __init__(self, blob):
        moveset.Bank.__init__(self, struct.pack("<2I", 1, 0) + b"X.", blob, b"")
        self.blob = blob


def _scalar_poses(bank, desc, count):
    """The poses of a scalar descriptor (types 11 and 13): [[float] * S] * count, as the game adds them up."""
    d = bank.data
    s, bits = struct.unpack_from("<HB", d, desc)
    if bits not in (4, 8, 16) or not s:
        raise MotionError("an animation curve is not as expected")
    trip = struct.unpack_from("<%df" % (3 * s), d, desc + 4)
    a, m, x = _f32(trip[0::3]), _f32(trip[1::3]), _f32(trip[2::3])
    at, row = desc + 4 + 12 * s, (s * bits + 7) // 8
    out = [list(x)]
    for k in range(count - 1):
        raw = d[at + k * row:at + (k + 1) * row]
        if bits == 16:
            q = struct.unpack("<%dH" % s, raw)
        elif bits == 8:
            q = raw
        else:
            q = [(raw[j // 2] >> (4 * (j & 1))) & 15 for j in range(s)]
        qm = _f32([q[j] * m[j] for j in range(s)])
        if bits == 4:
            x = _f32([_f(qm[j] + x[j]) + a[j] for j in range(s)])
        else:
            x = _f32([_f(_f(qm[j] + x[j]) + a[j]) if j % 4 == 0 else _f(_f(qm[j] + a[j]) + x[j]) for j in range(s)])
        out.append(list(x))
    return out


def _nlerp(p, q, w):
    dot = sum(a * b for a, b in zip(p, q))
    if dot < 0:
        q = [-c for c in q]
    r = [a + (b - a) * w for a, b in zip(p, q)]
    n = math.sqrt(sum(c * c for c in r)) or 1.0
    return [c / n for c in r]


def sample(bank, name, rest):
    """The body track ``name`` as one pose a tick: [[(x, y, z, w)] * BONES] * (duration + 1). ``rest``: the
    skeleton's rest rotations, for bones the track leaves alone. Types 11, 13, 18 and 19."""
    if name not in bank.records:
        raise MotionError("the animation %s is missing" % name)
    group = bank.records[name]
    if bank.u16(group) != 15:
        raise MotionError("the animation %s is not a group" % name)
    ticks = bank.u16(group + 10)
    frames = [[list(r) for r in rest] for _ in range(ticks + 1)]
    for i in reversed(range(bank.u16(group + 8))):          # the game evaluates the last curve first
        curve = bank.pointers[group + 12 + 4 * i]
        kind = bank.u16(curve)
        if kind == 11:
            count = bank.u16(curve + 8)
            poses = _scalar_poses(bank, bank.pointers[curve + 4], count)
            dest = struct.unpack_from("<%dH" % (len(poses[0]) // 4), bank.data, curve + 10)
            times = list(range(count))
        elif kind == 13:
            count = bank.u16(curve + 12)
            poses = _scalar_poses(bank, bank.pointers[curve + 4], count)
            dest = struct.unpack_from("<%dH" % (len(poses[0]) // 4), bank.data, curve + 14)
            times = [0] + list(struct.unpack_from("<%dH" % (count - 1), bank.data, bank.pointers[curve + 8]))
        elif kind in (18, 19):              # rotations only (lane 4), keys lerped then normalised
            for bone, qs in sample18_19(bank, curve, range(ticks + 1)).items():
                if bone >= BONES:
                    raise MotionError("the animation %s writes something else than rotations" % name)
                for t, q in enumerate(qs):
                    frames[t][bone] = list(q)
            continue
        else:
            raise MotionError("the animation %s has a curve this version cannot read (%d)" % (name, kind))
        for g, at in enumerate(dest):
            bone, lane = divmod(at, 12)
            if lane != 4 or bone >= BONES:
                raise MotionError("the animation %s writes something else than rotations" % name)
            k = 0
            for t in range(ticks + 1):
                while k + 1 < len(times) and times[k + 1] <= t:
                    k += 1
                p = poses[k][4 * g:4 * g + 4]
                if k + 1 < len(times) and kind == 13:
                    p = _nlerp(p, poses[k + 1][4 * g:4 * g + 4], (t - times[k]) / (times[k + 1] - times[k]))
                frames[t][bone] = list(p)
    return frames


# -- the game's compressed rotation curves (types 18 and 19; sub_000F5BD0, sub_000F2580) -----------------------

def _h(h): return struct.unpack('<f', struct.pack('<I', h))[0]
C15 = _h(0x38000080)   # ~1/32767   (type 18 offsets/scales, type 19 constants)
C2047 = _h(0x3a000801) # ~1/2047.5  (12-bit components)
C63 = _h(0x3c820821)   # 1/63       (6-bit deltas)
C127_5 = _h(0x3c008081)  # 1/127.5  (type 19 8-bit seeds)
C1_15 = _h(0x3d888889)   # 1/15     (type 19 4-bit deltas)
C65535 = _h(0x37800080)  # ~1/65535
TWO_PI = _h(0x40c90fdb); PI = _h(0x40490fdb)


def _c_times(bank, c, count):
    tp = bank.pointers.get(c + 8)
    if tp:
        return [0] + list(struct.unpack_from('<%dH' % (count - 1), bank.data, tp))
    return list(range(count))


def _c_norm(q):
    n = math.sqrt(sum(v * v for v in q)) or 1.0
    return [v / n for v in q]


def _c_qmul(a, b):   # Hamilton product a*b, (x, y, z, w)
    ax, ay, az, aw = a; bx, by, bz, bw = b
    return [aw * bx + ax * bw + ay * bz - az * by,
            aw * by - ax * bz + ay * bw + az * bx,
            aw * bz + ax * by - ay * bx + az * bw,
            aw * bw - ax * bx - ay * by - az * bz]


def _c_euler(ax, ay, az):   # sub_000EED20
    hx, hy, hz = ax * .5, ay * .5, az * .5
    cx, cy, cz = math.cos(hx), math.cos(hy), math.cos(hz)
    sx, sy, sz = math.sin(hx), math.sin(hy), math.sin(hz)
    return [sx * cz * cy - cx * sz * sy, cz * cx * sy + sz * sx * cy,
            sz * cx * cy - sx * cz * sy, sz * sx * sy + cz * cx * cy]


def _c_keys18(bank, c):
    """type 18 (class vtable 0x2b5e78, eval sub_000F5BD0): 4 x 12-bit seeds + 6-bit deltas, per-bone float scales."""
    d = bank.data
    count, B, K = struct.unpack_from('<HBB', d, c + 4)
    shift = d[c + 0x10]
    bones = list(d[bank.pointers[c + 12]:bank.pointers[c + 12] + B])
    cons = [struct.unpack_from('<8H', d, c + 0x12 + 16 * b) for b in range(B)]
    base = c + 0x12 + 16 * B
    per = 1 << shift
    stride = (3 * (per + 1) * B + 1) & ~1
    keys = []
    for k in range(count):
        blk, i = divmod(k, per)
        at = base + blk * stride
        row = []
        for b in range(B):
            w0, w1, w2 = struct.unpack_from('<3H', d, at + 6 * b)
            q = [(w0 >> 4) * C2047 - 1, (w1 >> 4) * C2047 - 1, (w2 >> 4) * C2047 - 1,
                 (((w0 & 15) << 8) + ((w1 & 15) << 4) + (w2 & 15)) * C2047 - 1]
            p = cons[b]
            for r in range(i):
                o = at + 6 * B + 3 * B * r + 3 * b
                b0, b1, b2 = d[o], d[o + 1], d[o + 2]
                v = (b0 >> 2, b1 >> 2, b2 >> 2, ((((b0 & 3) << 2) + (b1 & 3)) << 2) + (b2 & 3))
                for j in range(4):
                    q[j] += v[j] * (p[4 + j] * C15) * C63 + (p[j] * C15 - 1)
            row.append(_c_norm(q))
        keys.append(row)
    # K constant bones: ids after the block data, then (id list aligned to 2) K x 6-byte 12-bit quats
    nfull, rem = divmod(count, per)
    end = base + stride * nfull + ((rem + 1) * B * 3 if rem else 0)
    cb = list(d[end:end + K]); qat = (end + K + 1) & ~1
    consts = []
    for j in range(K):
        w0, w1, w2 = struct.unpack_from('<3H', d, qat + 6 * j)
        consts.append(_c_norm([(w0 >> 4) * C2047 - 1, (w1 >> 4) * C2047 - 1, (w2 >> 4) * C2047 - 1,
                             (((w0 & 15) << 8) + ((w1 & 15) << 4) + (w2 & 15)) * C2047 - 1]))
    return count, bones, keys, dict(zip(cb, consts))


def _c_keys19(bank, c):
    """type 19 (vtable 0x2b5de0, eval sub_000F2580): one joint-angle lane + a w' lane per bone, 8-bit seeds, 4-bit deltas."""
    d = bank.data
    count, B, shift = struct.unpack_from('<HBB', d, c + 4)
    bones = list(d[bank.pointers[c + 12]:bank.pointers[c + 12] + B])
    cons = [struct.unpack_from('<7H', d, c + 0x10 + 14 * b) for b in range(B)]
    base = c + 0x10 + 14 * B
    per = 1 << shift
    stride = ((per + 1) * B + 1) & ~1
    # static rotations per bone (sub_000F4600)
    ang = lambda u: u * TWO_PI * C65535 - PI
    pre = []
    for p in cons:
        a0, a1, kind = ang(p[0]), ang(p[1]), p[6] & 0xFF
        if kind == 0:   qa, qb = [0, 0, 0, 1], _c_euler(0, a0, a1)
        elif kind == 1: qa, qb = _c_euler(a0, 0, 0), _c_euler(0, 0, a1)
        else:           qa, qb = _c_euler(a0, a1, 0), [0, 0, 0, 1]
        pre.append((kind, qa, qb))
    keys = []
    for k in range(count):
        blk, i = divmod(k, per)
        at = base + blk * stride
        row = []
        for b in range(B):
            p = cons[b]; kind = pre[b][0]
            lane = 0 if kind == 0 else (1 if kind == 1 else 2)
            s = [0.0, 0.0, 0.0, 0.0]
            s[lane] = d[at + 2 * b] * C127_5 - 1
            s[3] = d[at + 2 * b + 1] * C127_5 - 1
            off_l, off_w = p[2] * C15 - 1, p[3] * C15 - 1
            sc_l, sc_w = p[4] * C15, p[5] * C15
            for r in range(i):
                v = d[at + (r + 2) * B + b]
                s[lane] += (v >> 4) * sc_l * C1_15 + off_l
                s[3] += (v & 15) * sc_w * C1_15 + off_w
            row.append(s)           # raw state; lerped then normalised per tick
        keys.append(row)
    return count, bones, keys, pre


def _c_compose19(s, pre):
    kind, A, Bq = pre
    q = _c_norm(s)                       # (qx,qy,qz,qw)
    if kind == 0:   Q = [q[0], 0, 0, q[3]]; return _c_qmul(Q, Bq)
    if kind == 1:   Q = [0, q[1], 0, q[3]]; return _c_qmul(Bq, _c_qmul(Q, A))
    Q = [0, 0, q[2], q[3]]; return _c_qmul(Q, A)


def sample18_19(bank, curve, ticks):
    t = bank.u16(curve)
    count = bank.u16(curve + 4)
    times = _c_times(bank, curve, count)
    if t == 18:
        _, bones, keys, consts = _c_keys18(bank, curve)
        value = lambda kk, j: kk[j]
        mix = lambda a, b, w: _c_norm([x + (y - x) * w for x, y in zip(a, b)])
    elif t == 19:
        _, bones, keys, pre = _c_keys19(bank, curve)
        value = lambda kk, j: kk[j]
        mix = None
        consts = {}
    else:
        raise ValueError('not a type 18/19 curve (%d)' % t)
    out = {b: [] for b in bones}
    for tk in ticks:
        if tk >= times[-1]: k0 = k1 = count - 1; w = 0.0
        elif tk <= 0: k0 = k1 = 0; w = 0.0
        else:
            k0 = max(i for i in range(count) if times[i] <= tk)
            k1 = k0 + 1; w = (tk - times[k0]) / (times[k1] - times[k0])
        for j, b in enumerate(bones):
            a, c2 = keys[k0][j], keys[k1][j]
            if t == 18:
                q = mix(a, c2, w)
            else:
                q = _c_compose19(_c_lerp(a, c2, w), pre[j])
            out[b].append(q)
    if t == 18:
        for b, q in consts.items():
            out[b] = [list(q) for _ in range(len(out[bones[0]]) if bones else 0)]
    return out


def _c_lerp(a, b, w):
    return [x + (y - x) * w for x, y in zip(a, b)]


# -- the root's position (type 20: 3 floats, keys at chosen ticks, 16-bit seeds and 8-bit steps) ------------------

C16, C2, C8 = struct.unpack("<3f", struct.pack("<3I", 0x37800080, 0x38000080, 0x3B808081))
VEC_SHIFT = 3                   # 8 keys a block, as every curve of the game's own


def vectors(bank, curve):
    """(times, [[x, y, z]] per key) of a type 20 curve with one channel, as the game derives them."""
    d = bank.data
    kind, _, _, _, count, chans, shift, consts = struct.unpack_from("<HHIIHHBB", d, curve)
    if kind == 20 and not chans and consts == 1:    # the body stays where it is: one place, no keys
        return [0], [list(struct.unpack_from("<3f", d, moveset._align(curve + 22, 4)))]
    if kind != 20 or chans != 1 or not count:       # (channels that stay still come after the keys: not the root)
        raise MotionError("a position curve is not as expected")
    t_at = bank.pointers.get(curve + 8)
    times = [0] + list(struct.unpack_from("<%dH" % (count - 1), d, t_at)) if t_at else list(range(count))
    v = struct.unpack_from("<3f3f3H3H", d, curve + 20)
    base, ext, off, rng = v[0:3], v[3:6], v[6:9], v[9:12]
    seed = [_f(ext[i] * C16) for i in range(3)]
    db = [_f(_f(_f(off[i] * ext[i]) * C2) - ext[i]) for i in range(3)]
    ds = [_f(_f(_f(rng[i] * ext[i]) * C2) * C8) for i in range(3)]
    per = 1 << shift
    at, keys = curve + 56, []
    while len(keys) < count:
        n = min(per, count - len(keys))
        cur = [_f(_f(q * seed[i]) + base[i]) for i, q in enumerate(struct.unpack_from("<3H", d, at))]
        keys.append(list(cur))
        for k in range(1, n):
            for i in range(3):
                cur[i] = _f(cur[i] + _f(_f(d[at + 3 + 3 * k + i] * ds[i]) + db[i]))
            keys.append(list(cur))
        at += moveset._align(3 * (n + 1), 2)
    return times, keys


def scalars(bank, curve):
    """(times, [[x, y, z]] per key) of a type 21 curve: like type 20, but each axis is a channel of its own (its
    float in the pose: 8, 9, 10), and the axes that stay where they are are one float each after the keys."""
    d = bank.data
    kind, _, _, _, count, chans, shift, consts = struct.unpack_from("<HHIIHHBB", d, curve)
    if kind != 21 or not count or chans + consts != 3:
        raise MotionError("a position curve is not as expected")
    t_at = bank.pointers.get(curve + 8)
    times = [0] + list(struct.unpack_from("<%dH" % (count - 1), d, t_at)) if t_at else list(range(count))
    dest = struct.unpack_from("<%dH" % chans, d, bank.pointers[curve + 4])
    step = []
    for c in range(chans):
        base, ext, off, rng = struct.unpack_from("<2f2H", d, curve + 20 + 12 * c)
        step.append((base, _f(ext * C16), _f(_f(_f(off * ext) * C2) - ext), _f(_f(_f(rng * ext) * C2) * C8)))
    per = 1 << shift
    at, rows = curve + 20 + 12 * chans, []
    while len(rows) < count:
        n = min(per, count - len(rows))
        cur = [_f(_f(q * step[c][1]) + step[c][0]) for c, q in enumerate(struct.unpack_from("<%dH" % chans, d, at))]
        rows.append(list(cur))
        for k in range(1, n):
            for c in range(chans):
                cur[c] = _f(cur[c] + _f(_f(d[at + 2 * chans + (k - 1) * chans + c] * step[c][3]) + step[c][2]))
            rows.append(list(cur))
        at += moveset._align(chans * (n + 1), 2)
    still = struct.unpack_from("<%dH" % consts, d, at)
    values = struct.unpack_from("<%df" % consts, d, moveset._align(at + 2 * consts, 4))
    if sorted(dest + still) != [8, 9, 10]:
        raise MotionError("a position curve is not as expected")
    keys = [[0.0, 0.0, 0.0] for _ in rows]
    for key, row in zip(keys, rows):
        for axis, v in list(zip(dest, row)) + list(zip(still, values)):
            key[axis - 8] = v
    return times, keys


def encode_vectors(path):
    """(36-byte descriptor, packed blocks, worst error) of a type 20 curve for ``path`` ([[x, y, z]], a key a tick).
    Each step is chosen against the value the game will have added up (no drift inside a block; a block starts anew
    from its 16-bit seed)."""
    if not 1 <= len(path) <= MAX_TICKS + 1 or any(len(p) != 3 or not all(map(math.isfinite, p)) for p in path):
        raise MotionError("a position path is not as expected")
    want = [_f32(p) for p in path]
    base, ext, off, rng, seed, db, ds = [], [], [], [], [], [], []
    for i in range(3):
        col = [p[i] for p in want]
        lo, hi = min(col), max(col)
        base.append(_f(lo))
        ext.append(_f(max(hi - lo, 1e-3)))
        seed.append(_f(ext[i] * C16))
        steps = [col[k] - col[k - 1] for k in range(1, len(col))] or [0.0]
        margin = 0.05 * (max(steps) - min(steps)) + 1e-4
        o = int(math.floor((min(steps) - margin + ext[i]) / (ext[i] * C2)))
        off.append(min(65535, max(0, o)))
        db.append(_f(_f(_f(off[i] * ext[i]) * C2) - ext[i]))
        r = int(math.ceil((max(steps) + margin - db[i]) / (255 * ext[i] * C2 * C8)))
        rng.append(min(65535, max(0, r)))
        ds.append(_f(_f(_f(rng[i] * ext[i]) * C2) * C8))
    head = struct.pack("<3f3f3H3H", *(base + ext + off + rng))
    per, out, worst, k = 1 << VEC_SHIFT, bytearray(), 0.0, 0
    while k < len(want):
        n = min(per, len(want) - k)
        block, cur = bytearray(), []
        for i in range(3):
            q = min(65535, max(0, int(round((want[k][i] - base[i]) / seed[i]))))
            block += struct.pack("<H", q)
            cur.append(_f(_f(q * seed[i]) + base[i]))
            worst = max(worst, abs(cur[i] - want[k][i]))
        for j in range(1, n):
            for i in range(3):
                q = min(255, max(0, int(round((want[k + j][i] - cur[i] - db[i]) / ds[i])))) if ds[i] else 0
                block.append(q)
                cur[i] = _f(cur[i] + _f(_f(q * ds[i]) + db[i]))
                worst = max(worst, abs(cur[i] - want[k + j][i]))
        block += bytes(moveset._align(len(block), 2) - len(block))
        out += block
        k += n
    return head, bytes(out), worst


def sample_path(bank, name):
    """The position track ``name`` (a group of one type 20 or 21 curve) as one [x, y, z] a tick."""
    group = bank.records[name]
    ticks = struct.unpack_from("<H", bank.data, group + 10)[0]
    curve = bank.pointers[group + 12]
    times, keys = (scalars if bank.u16(curve) == 21 else vectors)(bank, curve)
    out, k = [], 0
    for t in range(ticks + 1):
        while k + 1 < len(times) and times[k + 1] <= t:
            k += 1
        if k + 1 < len(times) and t > times[k]:
            w = (t - times[k]) / (times[k + 1] - times[k])
            out.append([a + (b - a) * w for a, b in zip(keys[k], keys[k + 1])])
        else:
            out.append(list(keys[k]))
    return out


MOVE_MAGIC = b"FFNYMOV1"        # an own move: magic, u16 bones, u16 poses, u8 animations, u8 0, u16 the landing
#                                 tick (NO_IMPACT: found from the thrown one's path), then per animation poses x
#                                 bones x 4 f32 (rotations) and poses x 3 f32 (the root's place)
NO_IMPACT = 0xFFFF
MAX_MOVE_TICKS = 600            # 20 s
IDENTITY = [0.0, 0.0, 0.0, 1.0]


# -- the hands (``_h``) ---------------------------------------------------------------------------------------
# Every move has a track of its own for the fingers: two curves of type 25 (left hand, right hand), each a list of
# (tick, number of a hand shape). The 32 shapes a hand, 15 finger joints each, are one file for all fighters
# (``assets/misc.viv``: ``share_hp.o``). The body track never moves a finger.

HAND_FILE, HAND_ARCHIVE = "share_hp.o", "assets/misc.viv"
SHAPES, JOINTS = 32, 15
FIST, FLAT, POINT, GRAB, LOOSE, SPREAD = 3, 2, 4, 20, 21, 1        # shapes by what they look like
MAX_HAND_KEYS = 64
HAND_CHANGE = 4                 # ticks a hand takes from one shape to the next


def hand_shapes(blob):
    """[(bone numbers, [[(x, y, z, w)] * JOINTS] * SHAPES)] of the left and the right hand (``share_hp.o``)."""
    bank = blob[struct.unpack_from("<I", blob, struct.unpack_from("<I", blob, 32)[0] + 40 + 16)[0]:]
    size, out = 16 * JOINTS * SHAPES, []
    for at in (0, size + 48):
        flat = struct.unpack_from("<%df" % (4 * JOINTS * SHAPES), bank, at)
        dest = struct.unpack_from("<%dH" % JOINTS, bank, at + size)
        if any(x % 12 != 4 or x // 12 >= BONES for x in dest):
            raise MotionError("the hand shapes are not as expected")
        out.append(([x // 12 for x in dest], [[flat[4 * (s * JOINTS + j):4 * (s * JOINTS + j) + 4] for j in range(JOINTS)]
                                              for s in range(SHAPES)]))
    return out


def hand_keys(bank, name):
    """[[(tick, shape)] of the left hand, of the right hand] of the track ``name`` (``..._h``)."""
    group, out = bank.records[name], [[], []]
    for i in range(bank.u16(group + 8)):
        curve = bank.pointers[group + 12 + 4 * i]
        count, hand = struct.unpack_from("<HB", bank.data, curve + 4)
        if bank.u16(curve) != 25 or hand > 1:
            raise MotionError("the hands of %s have a curve this version cannot read" % name)
        shapes, times = bank.pointers[curve + 8], bank.pointers[curve + 12]
        out[hand] = list(zip(struct.unpack_from("<%dH" % count, bank.data, times), bank.data[shapes:shapes + count]))
    return out


def hold_hands(frames, shapes, keys):
    """The fingers of ``frames`` (one pose a tick, changed in place) as the hands' ``keys`` hold them."""
    for (bones, poses), row in zip(shapes, keys):
        k = 0
        for t, frame in enumerate(frames if row else ()):
            while k + 1 < len(row) and row[k + 1][0] <= t:
                k += 1
            now, nxt = row[k], row[min(k + 1, len(row) - 1)]
            w = (t - now[0]) / (nxt[0] - now[0]) if nxt[0] > now[0] and t > now[0] else 0.0
            for bone, a, b in zip(bones, poses[now[1]], poses[nxt[1]]):
                frame[bone] = _nlerp(a, b, w)
    return frames


def held_hands(keys, last):
    """The keys of an own move of ``last`` ticks as the game needs them: it goes evenly from one shape to the next, so
    each shape gets a second key where the hand starts to change, ``HAND_CHANGE`` ticks before the next. The last shape
    gets one on the last tick: none of the game's own 16968 lists has a single key and nearly all end with the move."""
    out = []
    for row in keys:
        held = list(row[:1])
        for (t, s), key in zip(row, row[1:]):
            if key[0] - HAND_CHANGE > t and key[1] != s:
                held.append((key[0] - HAND_CHANGE, s))
            held.append(key)
        if held and held[-1][0] < last:
            held.append((last, held[-1][1]))
        out.append(held)
    return out


def hand_problems(keys):
    """What is wrong with the hands' keys, or ""."""
    if len(keys) != 2:
        return "there are two hands"
    for row in keys:
        if not 1 <= len(row) <= MAX_HAND_KEYS or row[0][0] != 0:
            return "a hand has 1 to %d shapes, the first at the start" % MAX_HAND_KEYS
        if any(not 0 <= s < SHAPES for _, s in row) or any(b[0] <= a[0] for a, b in zip(row, row[1:])):
            return "the hands' shapes are not in order"
    return ""


def _spread(count, *keys):
    """Hand keys inside an animation of ``count`` poses, each a tick after the one before; what is left at its end goes."""
    row = []
    for t, s in keys:
        t = max(0 if not row else row[-1][0] + 1, int(t))
        if t < count:
            row.append((t, s))
    return row


def strike_hands(limb, hit, count):
    """Both hands' keys for a strike whose file has none: loose while it winds up, a fist from before the hit until
    after it, the other hand closed in the guard. ``limb``: "right hand", "left foot", ..."""
    guard = _spread(count, (0, FIST))
    if not limb or not limb.endswith("hand"):
        return [guard, list(guard)]
    blow = _spread(count, (0, FIST), (hit * 0.35, LOOSE), (hit * 0.75, FIST), (hit + 12, LOOSE), (hit + 22, FIST))
    return [blow, guard] if limb.startswith("left") else [guard, blow]


def throw_hands(impact, count):
    """[the thrower's hands' keys, the thrown one's] for a throw whose file has none: the thrower grabs and lets go as
    the other lands, whose hands open in the air."""
    grab = _spread(count, (0, LOOSE), (min(8, impact * 0.3), GRAB), (impact + 3, LOOSE))
    fall = _spread(count, (0, LOOSE), (impact * 0.5, SPREAD), (impact + 6, LOOSE))
    return [[grab, list(grab)], [fall, list(fall)]]


HAND_PLAYER = struct.pack("<5I", 0, 0, 25, 0, 0)


def _hand(side, row):
    """A child builder: the type 25 curve of one hand. The game plays such a curve with an object it keeps in the file,
    in the 20 bytes before the curve (``HAND_PLAYER``, as every list of the game's has it)."""
    def build(data):
        s_at = _put(data, bytes(s for _, s in row), 4)
        t_at = _put(data, struct.pack("<%dH" % len(row), *(t for t, _ in row)), 4)
        data.extend(bytes(-(len(data) + len(HAND_PLAYER)) % 16) + HAND_PLAYER)
        at = _put(data, struct.pack("<HHHBBII", 25, 0, len(row), side, 0, s_at, t_at), 16)
        return at, [at + 8, at + 12]
    return build


def retime(t, last, own_impact, impact, length):
    """Where ``warp`` puts tick ``t`` of an animation of ``last`` ticks (the way back: the arguments mirrored)."""
    if impact is None or own_impact is None or not 0 < impact < length or not 0 < own_impact < last:
        return t * length / last
    if t <= own_impact:
        return t * impact / own_impact
    return impact + (t - own_impact) * (length - impact) / (last - own_impact)


def warp_hands(keys, last, own_impact, impact, length):
    """The hands' keys moved as ``warp`` moves the poses of an animation of ``last`` ticks."""
    return [sorted({min(length, int(round(retime(t, last, own_impact, impact, length)))): s for t, s in row}.items())
            for row in keys]


def move_tracks(name, poses, path, hands=None):
    """``rewrite``'s groups for an own move animation ``name``: its body (``_s``), its root's place (``_t``), its
    turn (``_d``: none, the body turns in ``_s``) and its hands (``_h``; None: the move's as they are)."""
    if not 2 <= len(poses) <= MAX_MOVE_TICKS + 1 or len(path) != len(poses):
        raise MotionError("a move's animation has 2 to %d poses and a place for each" % (MAX_MOVE_TICKS + 1))
    ticks = len(poses) - 1
    out = {name + "_s": (ticks, [_rotations(poses)]),
           name + "_t": (ticks, [_path(path)]),
           name + "_d": (ticks, [_rotations([[IDENTITY]] * 2, bones=[0])])}
    if hands:
        if any(len(row) < 2 or row[-1][0] != ticks for row in hands):
            raise MotionError("a hand's shapes go on to the end of the move")
        out[name + "_h"] = (ticks, [_hand(side, row) for side, row in enumerate(hands)])
    return out


def pack_move(animations, impact=None, hands=None):
    """The bytes of an own move file for [(poses, root path)] (a throw: the thrower's, then the thrown's);
    ``impact``: the tick the thrown one lands (None: ``find_impact``). ``hands``: per animation the hands' keys
    (``hand_keys``), or None for the hands of the move it replaces."""
    if not 1 <= len(animations) <= 4:
        raise MotionError("a move has 1 to 4 animations")
    count = len(animations[0][0])
    if not 2 <= count <= MAX_MOVE_TICKS + 1:
        raise MotionError("a move lasts 2 to %d poses" % (MAX_MOVE_TICKS + 1))
    if impact is not None and not 0 < impact < count - 1:
        raise MotionError("the landing must be inside the move")
    out = bytearray(MOVE_MAGIC + struct.pack("<HHBBH", BONES, count, len(animations), 1 if hands else 0,
                                             NO_IMPACT if impact is None else impact))
    for poses, path in animations:
        if len(poses) != count or len(path) != count or any(len(p) != 3 for p in path):
            raise MotionError("the animations of a move have the same number of poses and places")
        out += _f32([c for pose in _continuous(poses) for q in pose for c in q]).tobytes()
        out += _f32([c for p in path for c in p]).tobytes()
    if hands:
        out += _pack_hands(hands, len(animations), count)
    return bytes(out)


def _pack_hands(hands, n, count):
    if len(hands) != n:
        raise MotionError("every animation of a move has its own hands")
    out = b""
    for keys in hands:
        why = hand_problems(keys) or ("the hands go on after the move" if any(r[-1][0] >= count for r in keys) else "")
        if why:
            raise MotionError(why)
        for row in keys:
            out += struct.pack("<H", len(row)) + b"".join(struct.pack("<HH", t, s) for t, s in row)
    return out


def with_hands(blob, hands):
    """The move file ``blob`` with other hands: the hands' keys of every animation, or None for none of its own."""
    read_move(blob)
    _, count, n = struct.unpack_from("<HHB", blob, 8)
    out = bytearray(blob[:16 + n * count * (16 * BONES + 12)])
    out[13] = 1 if hands else 0
    if hands:
        out += _pack_hands(hands, n, count)
    return bytes(out)


def read_move(blob):
    """[(poses, root path, impact tick, hands' keys or None)] from an own move file (the impact the file's, else for a
    throw ``find_impact``'s and for a strike None; the same for every animation); MotionError when it is not one."""
    if blob[:8] != MOVE_MAGIC or len(blob) < 16:
        raise MotionError("not a move file")
    bones, count, n, handed, impact = struct.unpack_from("<HHBBH", blob, 8)
    size = count * (16 * bones + 12)
    if bones != BONES or not 2 <= count <= MAX_MOVE_TICKS + 1 or not 1 <= n <= 4 or handed > 1 \
            or (len(blob) < 16 + n * size if handed else len(blob) != 16 + n * size) or (impact != NO_IMPACT and not 0 < impact < count - 1):
        raise MotionError("the move file is damaged")
    out = []
    for i in range(n):
        flat = array("f")
        flat.frombytes(blob[16 + i * size:16 + (i + 1) * size])
        rot = 4 * bones * count
        poses = [[list(flat[(k * bones + b) * 4:(k * bones + b) * 4 + 4]) for b in range(bones)] for k in range(count)]
        path = [list(flat[rot + 3 * k:rot + 3 * k + 3]) for k in range(count)]
        if not all(math.isfinite(c) for c in flat):
            raise MotionError("the move file is damaged")
        out.append((_continuous(poses), path))
    if impact == NO_IMPACT:
        impact = find_impact(out[-1][1]) if n > 1 else None
    hands = _read_hands(blob, 16 + n * size, n, count) if handed else [None] * n
    return [(poses, path, impact, keys) for (poses, path), keys in zip(out, hands)]


def _read_hands(blob, at, n, count):
    out = []
    try:
        for _ in range(n):
            keys = []
            for _ in range(2):
                k = struct.unpack_from("<H", blob, at)[0]
                flat = struct.unpack_from("<%dH" % (2 * k), blob, at + 2)
                keys.append(list(zip(flat[0::2], flat[1::2])))
                at += 2 + 4 * k
            if hand_problems(keys) or any(row[-1][0] >= count for row in keys):
                raise MotionError("the move file is damaged")
            out.append(keys)
    except struct.error as e:
        raise MotionError("the move file is damaged") from e
    if at != len(blob):
        raise MotionError("the move file is damaged")
    return out


MAX_MOVE_FILE = 16 + 4 * ((MAX_MOVE_TICKS + 1) * (16 * BONES + 12) + 2 * (2 + 4 * MAX_HAND_KEYS))

# The limbs a strike hits with: (label, the skeleton's bone)
LIMBS = (("left hand", "L_hand"), ("right hand", "R_hand"), ("left foot", "L_foot"), ("right foot", "R_foot"))


def _qrot(q, v):
    x, y, z, w = q
    tx, ty, tz = 2 * (y * v[2] - z * v[1]), 2 * (z * v[0] - x * v[2]), 2 * (x * v[1] - y * v[0])
    return [v[0] + w * tx + y * tz - z * ty, v[1] + w * ty + z * tx - x * tz, v[2] + w * tz + x * ty - y * tx]


def _qmul(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return [aw * bx + ax * bw + ay * bz - az * by, aw * by - ax * bz + ay * bw + az * bx,
            aw * bz + ax * by - ay * bx + az * bw, aw * bw - ax * bx - ay * by - az * bz]


def positions(skeleton, pose, root):
    """Every bone's place in the fighter's frame for one pose (local rotations x, y, z, w a bone), the root bone at
    ``root``. ``skeleton``: [(parent index or -1, rest translation)] in bone order (parents first)."""
    rot, out = [], []
    for b, (parent, offset) in enumerate(skeleton):
        if parent < 0:
            rot.append(list(pose[b]))
            out.append(list(root))
        else:
            rot.append(_qmul(rot[parent], pose[b]))
            step = _qrot(rot[parent], offset)
            out.append([p + s for p, s in zip(out[parent], step)])
    return out


def strike(skeleton, names, poses, path, tick=None):
    """(limb label, tick) of a strike: the hand or foot that moves fastest to the front (+z) against the hips, and
    the tick it is furthest to the front after that (``tick`` given: the limb fastest in the ticks before it). ``names``: the bones' names."""
    hip = names.index("hip") if "hip" in names else 0
    ends = [(label, names.index(bone)) for label, bone in LIMBS if bone in names]
    if not ends or len(poses) < 3:
        return None, tick
    rel = []
    for pose, root in zip(poses, path):
        where = positions(skeleton, pose, root)
        rel.append([[a - b for a, b in zip(where[i], where[hip])] for _, i in ends])

    def speed(k, j):
        return rel[k][j][2] - rel[k - 1][j][2]

    lo, hi = (1, len(poses)) if tick is None else (max(1, tick - 6), max(2, min(len(poses), tick + 1)))
    k, j = max(((k, j) for k in range(lo, hi) for j in range(len(ends))), key=lambda kj: speed(*kj))
    if tick is None:
        reach = [r[j][2] for r in rel]
        tick = k
        while tick + 1 < len(poses) - 1 and reach[tick + 1] >= reach[tick]:
            tick += 1
        while tick - 1 > k and reach[tick - 1] >= 0.96 * reach[tick]:       # as soon as it is there, not when it leaves
            tick -= 1
        tick = max(1, min(len(poses) - 2, tick))
    return ends[j][0], tick


def find_impact(path):
    """The tick a thrown fighter lands, from its root's height: the end of its fastest fall (where the fall has
    slowed to a fifth); the middle when it never falls."""
    h = [p[1] for p in path]
    fall = [h[k - 1] - h[k] for k in range(1, len(h))]
    if not fall or max(fall) <= 0.05:
        return max(1, min(len(path) - 2, len(path) // 2))
    k = max(range(len(fall)), key=lambda i: fall[i])
    while k + 1 < len(fall) and fall[k + 1] > 0.2 * fall[k] and fall[k + 1] > 0.05:
        k += 1
    return max(1, min(len(path) - 2, k + 1))


def warp(poses, path, own_impact, impact, length):
    """``poses`` and ``path`` (one a tick) retimed to last ``length`` ticks with the own landing tick
    ``own_impact`` on the move's ``impact`` (None: evenly). Rotations are blended along the shorter way."""
    last = len(poses) - 1
    if impact is not None and own_impact is not None and 0 < impact < length and 0 < own_impact < last:
        def source(t):
            return t * own_impact / impact if t <= impact else \
                own_impact + (t - impact) * (last - own_impact) / (length - impact)
    else:
        def source(t):
            return t * last / length
    out_p, out_t = [], []
    for t in range(length + 1):
        s = min(float(last), max(0.0, source(t)))
        k = min(int(s), last - 1)
        w = s - k
        out_p.append([_nlerp(a, b, w) if w else list(a) for a, b in zip(poses[k], poses[k + 1])])
        out_t.append([a + (b - a) * w for a, b in zip(path[k], path[k + 1])])
    return out_p, out_t


def body_ticks(blob, token):
    """How many ticks (30 a second) the body track ``<token>_s`` of a camera bank's body object lasts."""
    bank = BodyBank(blob)
    if token + "_s" not in bank.records:
        raise MotionError("the animation %s_s is missing" % token)
    return bank.u16(bank.records[token + "_s"] + 10)


def template_ticks(v2ta, template_model, kind):
    """The ticks of the template model's entrance (``kind`` "intro") or victory pose ("victory"): an own animation
    is played that long. ``v2ta``: names() and read(name) of ``assets/v2ta.viv`` (a ``viv.Archive``)."""
    from . import viv
    prefix = dict((k, p) for k, p, _ in KINDS)[kind]
    token = prefix + template_model.upper().replace("V2IP_", "")
    names = {n.lower(): n for n in v2ta.names()}
    if (token + ".viv").lower() not in names:
        raise MotionError("the game has no %s" % token)
    inner = viv.Archive(v2ta.read(names[(token + ".viv").lower()]))
    return body_ticks(viv.unwrap(inner.raw(token + ".o")), token)


def fit(frames, ticks):
    """``frames`` made ``ticks`` + 1 poses long: the end cut, or the last pose held."""
    if not frames:
        raise MotionError("the animation has no poses")
    out = [[list(q) for q in f] for f in frames[:ticks + 1]]
    while len(out) < ticks + 1:
        out.append([list(q) for q in out[-1]])
    return out


# -- writing ------------------------------------------------------------------------------------------------

def _continuous(frames, bones=None):
    """Unit quaternions with no sign flip from one pose to the next (the game interpolates them as they are)."""
    out, last = [], None
    for frame in frames:
        if len(frame) != (BONES if bones is None else len(bones)):
            raise MotionError("a pose has %d bones, the fighter skeleton has %d" % (len(frame), BONES))
        pose = []
        for b, q in enumerate(frame):
            n = math.sqrt(sum(c * c for c in q))
            if not (0.5 < n < 2.0) or not all(math.isfinite(c) for c in q):
                raise MotionError("a pose has a rotation that is not a rotation")
            q = [c / n for c in q]
            if last is not None and sum(a * b for a, b in zip(q, last[b])) < 0:
                q = [-c for c in q]
            pose.append(q)
        out.append(pose)
        last = pose
    return out


def encode_curve(frames):
    """(descriptor bytes, worst error): a type 11 descriptor with every bone, one pose a tick, 16-bit steps. The
    steps are chosen against the poses the game will add up (no drift)."""
    if not 1 <= len(frames) <= MAX_TICKS + 1:
        raise MotionError("an animation has 1 to %d poses" % (MAX_TICKS + 1))
    return _encode_scalars([[c for q in pose for c in q] for pose in _continuous(frames)])


def _encode_scalars(values):
    """(descriptor bytes, worst error) of a type 11 descriptor for ``values`` (poses x scalars, a multiple of 4)."""
    if not 1 <= len(values) <= MAX_TICKS + 1:
        raise MotionError("an animation has 1 to %d poses" % (MAX_TICKS + 1))
    want = [_f32(v) for v in values]
    s = len(want[0])
    lo = [min((want[k][j] - want[k - 1][j] for k in range(1, len(want))), default=0.0) for j in range(s)]
    hi = [max((want[k][j] - want[k - 1][j] for k in range(1, len(want))), default=0.0) for j in range(s)]
    m = _f32([(h - l) * 1.002 / 65535 if h > l else 0.0 for l, h in zip(lo, hi)])
    a = _f32([l - 0.001 * (h - l) for l, h in zip(lo, hi)])
    x, rows, worst = _f32(want[0]), [], 0.0
    for k in range(1, len(want)):
        q, nx = [0] * s, array("f", x)
        for j in range(s):
            if m[j]:
                base = x[j] + a[j]
                q[j] = min(65535, max(0, int(round((want[k][j] - base) / m[j]))))
                qm = _f(q[j] * m[j])
                nx[j] = _f(_f(qm + x[j]) + a[j]) if j % 4 == 0 else _f(_f(qm + a[j]) + x[j])
            worst = max(worst, abs(nx[j] - want[k][j]))
        rows.append(struct.pack("<%dH" % s, *q))
        x = nx
    head = struct.pack("<HBB", s, 16, 0) + b"".join(struct.pack("<3f", a[j], m[j], want[0][j]) for j in range(s))
    return head + b"".join(rows), worst


def _put(data, blob, align):
    data.extend(bytes(moveset._align(len(data), align) - len(data)))
    at = len(data)
    data.extend(blob)
    return at


def _rotations(frames, bones=None):
    """A child builder: a type 11 curve of the bones' rotations (``bones``: their numbers, all when None)."""
    def build(data):
        picked = frames if bones is None else [[pose[b] for b in bones] for pose in frames]
        desc, worst = _encode_scalars([[c for q in pose for c in q] for pose in _continuous(picked, bones)])
        if worst > 1e-3:
            raise MotionError("the animation moves too much between two poses to be stored")
        d_at = _put(data, desc, 16)
        dest = [12 * b + 4 for b in (range(BONES) if bones is None else bones)]
        at = _put(data, struct.pack("<HHIH", 11, 0, d_at, len(frames)) + struct.pack("<%dH" % len(dest), *dest), 16)
        return at, [at + 4]
    return build


def _path(path, dest=8):
    """A child builder: a type 20 curve of one 3-float channel (the root's position), a key a tick."""
    def build(data):
        head, packed, worst = encode_vectors(path)
        if worst > 0.05:
            raise MotionError("the fighter moves too far between two poses to be stored")
        n = len(path)
        d_at = _put(data, struct.pack("<H", dest), 4)
        t_at = _put(data, struct.pack("<%dH" % (n - 1), *range(1, n)), 4) if n > 1 else 0
        at = _put(data, struct.pack("<HHIIHHBBH", 20, 0, d_at, t_at, n, 1, VEC_SHIFT, 0, 0) + head + packed, 16)
        return at, [at + 4] + ([at + 8] if t_at else [])
    return build


def rewrite(bank, tracks):
    """(data, links) of ``bank`` (a ``moveset.Bank``) with the groups ``tracks`` {record name: (ticks, [child
    builder])} made anew: the old group's header (its attribute map), the new children, the new duration. The old
    curves stay in the object, unused; names, order and every other record are as they were."""
    data, links = bytearray(bank.data), list(bank.slots)
    at_of = {}
    for name, (ticks, children) in tracks.items():
        if name not in bank.records:
            raise MotionError("the animation %s is missing" % name)
        old = bank.records[name]
        if struct.unpack_from("<H", bank.data, old)[0] != 15:
            raise MotionError("the animation %s is not a group" % name)
        kids = []
        for build in children:
            at, more = build(data)
            kids.append(at)
            links.extend(more)
        head = bytearray(bank.data[old:old + 12])
        struct.pack_into("<HH", head, 8, len(kids), ticks)
        g_at = _put(data, bytes(head) + struct.pack("<%dI" % len(kids), *kids), 16)
        if old + 4 in bank.pointers:            # the attribute map, shared with the old group
            links.append(g_at + 4)
        links.extend(g_at + 12 + 4 * i for i in range(len(kids)))
        at_of[name.encode("ascii")] = g_at
    rows = bank.pointers[bank.root + 16]
    names = bank.pointers[bank.root + 20]
    for i in range(bank._u32(bank.root + 4)):
        at = bank.pointers[names + 4 * i]
        key = bank.data[at:bank.data.index(b"\0", at)]
        if key in at_of:
            struct.pack_into("<I", data, rows + 4 * i, at_of[key])
    data.extend(bytes(moveset._align(len(data) + 8, 64) - len(data)))
    return bytes(data), links


def replace_body(blob, token, frames):
    """``blob`` (a camera bank's body object, ``CI_109A.o``) with the track ``<token>_s`` replaced by ``frames``
    ([[(x, y, z, w)] * BONES] * poses, one pose a tick; the track then lasts len(frames) - 1 ticks). The old curves
    stay in the object, unused; everything else (``_t``, the names, the root) is as it was."""
    if not 1 <= len(frames) <= MAX_TICKS + 1:
        raise MotionError("an animation has 1 to %d poses" % (MAX_TICKS + 1))
    bank = BodyBank(blob)
    data, links = rewrite(bank, {token + "_s": (len(frames) - 1, [_rotations(frames)])})
    ordinal, relocations = moveset._object(bank, data, bank.root, links)
    return ordinal + relocations


# -- the pack's own file --------------------------------------------------------------------------------------

def pack_motion(frames):
    """The bytes of an own animation file (``MAGIC``)."""
    frames = _continuous(frames)
    if not 2 <= len(frames) <= MAX_TICKS + 1:
        raise MotionError("an animation has 2 to %d poses" % (MAX_TICKS + 1))
    flat = _f32([c for pose in frames for q in pose for c in q])
    return MAGIC + struct.pack("<HH", BONES, len(frames)) + flat.tobytes()


def read_motion(blob):
    """[[(x, y, z, w)] * BONES] * poses from an own animation file; MotionError when it is not one."""
    if blob[:8] != MAGIC or len(blob) < 12:
        raise MotionError("not an animation file")
    bones, count = struct.unpack_from("<HH", blob, 8)
    if bones != BONES or not 2 <= count <= MAX_TICKS + 1 or len(blob) != 12 + 16 * bones * count:
        raise MotionError("the animation file is damaged")
    flat = array("f")
    flat.frombytes(blob[12:])
    return _continuous([[list(flat[(k * bones + b) * 4:(k * bones + b) * 4 + 4]) for b in range(bones)]
                        for k in range(count)])
