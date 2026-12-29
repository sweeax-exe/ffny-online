"""A new fighter's own entrance and victory pose (setup/ffnycontent/motion.py and the new-fighter op's ``motions``).
The bank tests need the user's own dump. docs/research/fighter-motion.md."""
import json
import math
import random
import struct
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "setup"))
sys.path.insert(0, str(Path(__file__).parent))

import content_compose  # noqa: E402
from ffnycontent import motion as mo, newfighter as nf, viv  # noqa: E402
from test_new_fighter_pack import GAME, composed, make_pack, record  # noqa: E402

needs_game = pytest.mark.skipif(GAME is None, reason="needs the user's own dump")


def turn(axis, angle):
    s = math.sin(angle / 2)
    return [axis[0] * s, axis[1] * s, axis[2] * s, math.cos(angle / 2)]


def wave(count, bones=mo.BONES, seed=1):
    """Smooth made-up poses: every bone turning about its own axis at its own speed."""
    rnd = random.Random(seed)
    axes = []
    for _ in range(bones):
        v = [rnd.uniform(-1, 1) for _ in range(3)]
        n = math.sqrt(sum(c * c for c in v))
        axes.append([c / n for c in v])
    speed = [rnd.uniform(0.01, 0.12) for _ in range(bones)]
    return [[turn(axes[b], 1.5 * math.sin(k * speed[b])) for b in range(bones)] for k in range(count)]


def close(a, b, tol):
    """Two pose lists the same within ``tol`` per component (q and -q are the same rotation)."""
    worst = 0.0
    for fa, fb in zip(a, b):
        for qa, qb in zip(fa, fb):
            worst = max(worst, min(max(abs(x - y) for x, y in zip(qa, qb)), max(abs(x + y) for x, y in zip(qa, qb))))
    return len(a) == len(b) and worst <= tol


def test_the_pack_file_round_trips():
    frames = wave(40)
    blob = mo.pack_motion(frames)
    assert blob[:8] == mo.MAGIC and len(blob) == 12 + 16 * mo.BONES * 40
    assert close(mo.read_motion(blob), frames, 1e-6)
    for bad in (b"", blob[:-4], b"XXXXXXXX" + blob[8:], blob[:8] + b"\x05\x00" + blob[10:]):
        with pytest.raises(mo.MotionError):
            mo.read_motion(bad)
    with pytest.raises(mo.MotionError):
        mo.pack_motion(wave(3, bones=10))
    with pytest.raises(mo.MotionError):
        mo.pack_motion([[[0, 0, 0, 0]] * mo.BONES] * 2)


def test_signs_are_made_continuous():
    frames = wave(6)
    frames[3] = [[-c for c in q] for q in frames[3]]            # the same rotations, the other sign
    out = mo.read_motion(mo.pack_motion(frames))
    for k in range(1, 6):
        assert all(sum(a * b for a, b in zip(p, q)) > 0 for p, q in zip(out[k - 1], out[k]))


def test_fit_cuts_or_holds():
    frames = wave(10)
    assert len(mo.fit(frames, 4)) == 5 and mo.fit(frames, 4)[4] == frames[4]
    long = mo.fit(frames, 14)
    assert len(long) == 15 and all(f == frames[9] for f in long[9:])


def test_the_curve_adds_up_to_the_poses():
    """The 16-bit steps are chosen against the poses the game adds up, so nothing drifts over a long animation."""
    frames = mo._continuous(wave(400))
    desc, worst = mo.encode_curve(frames)
    assert worst < 2e-5
    assert len(desc) == 4 + 12 * mo.SCALARS + 399 * 2 * mo.SCALARS


@pytest.mark.parametrize("motions, why", [
    ({"version": 1, "own": ["intro"]}, None),
    ({"version": 1, "own": ["intro", "victory"]}, None),
    ({"version": 2, "own": ["intro"]}, "version"),
    ({"version": 1, "own": []}, "own"),
    ({"version": 1, "own": ["intro", "intro"]}, "own"),
    ({"version": 1, "own": ["blazin"]}, "own"),
    ({"version": 1, "own": ["intro"], "extra": 1}, "version"),
])
def test_op_rules(motions, why):
    op = nf.make_op(55, "V2IP_109A", "V2IP_7A1A", "First", motions=motions)
    problems = nf.op_problems(op)
    assert (not problems) if why is None else any(why in p for p in problems)


@pytest.fixture(scope="module")
def v2ta():
    return viv.Archive(str(GAME / "assets" / "v2ta.viv"))


def body(v2ta, token):
    return viv.unwrap(viv.Archive(v2ta.read(token + ".viv")).raw(token + ".o"))


@needs_game
@pytest.mark.parametrize("token", ["CI_109A", "CE_109A", "CI_201A", "CE_124A"])
def test_the_games_own_bodies_written_again_read_the_same(v2ta, token):
    """A retail body track (type 13, keys at chosen ticks) as one own type 11 curve: the same poses."""
    rest = [[0.0, 0.0, 0.0, 1.0]] * mo.BONES
    blob = body(v2ta, token)
    frames = mo.sample(mo.BodyBank(blob), token + "_s", rest)
    new = mo.replace_body(blob, token, frames)
    bank = mo.BodyBank(new)
    assert set(bank.records) == set(mo.BodyBank(blob).records)
    group = bank.records[token + "_s"]
    assert bank.u16(group) == 15 and bank.u16(group + 8) == 1 and bank.u16(group + 10) == len(frames) - 1
    assert bank.u16(bank.pointers[group + 12]) == 11
    assert bank.data[bank.pointers[group + 4]:bank.pointers[group + 4] + 12] == \
        mo.BodyBank(blob).data[mo.BodyBank(blob).pointers[mo.BodyBank(blob).records[token + "_s"] + 4]:][:12]
    assert close(mo.sample(bank, token + "_s", rest), mo._continuous(frames), 1e-3)
    assert mo.body_ticks(new, token) == mo.body_ticks(blob, token)


@needs_game
def test_template_ticks(v2ta):
    assert mo.template_ticks(v2ta, "V2IP_109A", "intro") == 111
    assert mo.template_ticks(v2ta, "V2IP_109A", "victory") == 131
    with pytest.raises(mo.MotionError):
        mo.template_ticks(v2ta, "V2IP_999A", "intro")


@needs_game
def test_a_pack_with_own_animations_is_composed(tmp_path):
    pack = make_pack(tmp_path / "p", "V2IP_7A1A", "First")
    info = json.loads((pack / "install.json").read_text(encoding="utf-8"))
    info["ops"][0]["motions"] = {"version": 1, "own": ["victory"]}
    (pack / "install.json").write_text(json.dumps(info), encoding="utf-8")
    data = tmp_path / "data"
    data.mkdir()
    got = content_compose.compose(data, GAME, [record(pack, "p", 1, 101)])
    assert got["skipped"] and "motion/victory.ffnymot" in got["skipped"][0][1]       # the file is missing
    frames = wave(132)
    (pack / "motion").mkdir()
    (pack / "motion" / "victory.ffnymot").write_bytes(mo.pack_motion(frames))
    data = tmp_path / "data2"                                   # a fresh install
    data.mkdir()
    got = content_compose.compose(data, GAME, [record(pack, "p", 1, 101)])
    assert got["applied"] == ["p"]
    v2ta = viv.Archive(str(composed(data, "assets/v2ta.viv")))
    own = mo.BodyBank(body(v2ta, "CE_7A1A"))
    assert close(mo.sample(own, "CE_7A1A_s", [[0.0, 0.0, 0.0, 1.0]] * mo.BONES), mo._continuous(frames), 1e-3)
    intro = mo.BodyBank(body(v2ta, "CI_7A1A"))                  # the entrance stays the template's
    assert intro.u16(intro.pointers[intro.records["CI_7A1A_s"] + 12]) == 13


# -- own move animations (stage 3) ------------------------------------------------------------------------------

from ffnycontent import moveset as ms  # noqa: E402


def path_of(count, lift=10.0):
    """A thrown one's root: up, then down at 70 % of the way."""
    out = []
    for k in range(count):
        t = k / (count - 1)
        h = 10.0 + lift * math.sin(math.pi * min(t / 0.7, 1.0)) - (8.0 if t > 0.7 else 0.0) * min(1.0, (t - 0.7) * 10)
        out.append([0.0, h, -5.0 * t])
    return out


def test_the_move_file_round_trips():
    a, b = (wave(30, seed=2), path_of(30, 0)), (wave(30, seed=3), path_of(30))
    blob = mo.pack_move([a, b], impact=20)
    got = mo.read_move(blob)
    assert len(got) == 2 and [g[2] for g in got] == [20, 20]
    assert close(got[1][0], b[0], 1e-6) and max(abs(x - y) for p, q in zip(got[1][1], b[1]) for x, y in zip(p, q)) < 1e-5
    auto = mo.read_move(mo.pack_move([a, b]))
    assert auto[0][2] == mo.find_impact(auto[1][1])
    for bad in (blob[:-4], b"FFNYMOV0" + blob[8:]):
        with pytest.raises(mo.MotionError):
            mo.read_move(bad)
    with pytest.raises(mo.MotionError):
        mo.pack_move([a, (wave(31), path_of(31))])
    with pytest.raises(mo.MotionError):
        mo.pack_move([a], impact=29)


def test_the_landing_is_found_and_put_on_the_moves():
    path = path_of(100)
    k = mo.find_impact(path)
    assert 76 <= k <= 82                                        # the end of the drop after 70 %
    poses, out = mo.warp(wave(100), path, k, 38, 85)
    assert len(poses) == len(out) == 86
    assert out[38] == pytest.approx(path[k], abs=1e-4) and out[85] == pytest.approx(path[99], abs=1e-4)
    _, even = mo.warp(wave(100), path, k, None, 50)            # no landing in the move: evenly
    assert even[25] == pytest.approx([(a + b) / 2 for a, b in zip(path[49], path[50])], abs=1e-4)


def test_the_root_path_round_trips():
    path = path_of(120)
    head, packed, worst = mo.encode_vectors(path)
    assert worst < 0.02 and len(head) == 36


@needs_game
def test_the_games_own_paths_written_again_read_the_same():
    bank = ms.Bank(*(viv.Archive(str(GAME / ms.BANKS)).read("wres010.%s" % p) for p in ms.BANK_PARTS))
    for name in ("N04F4_A_t", "N04F4_B_t", "N0368_B_t"):
        path = mo.sample_path(bank, name)
        _, _, worst = mo.encode_vectors(path)
        assert worst < 0.02


@needs_game
def test_hit_rows_give_the_landing():
    lists = ms.MoveLists((GAME / ms.LISTS).read_bytes())
    first = lists.entry(10, 1)[2]                               # Doc's quick grab + punch: N04F4_A, N04F4_B
    assert lists.row_ticks(first) == {"hit": (None, None), "sync": 60, "window": (None, None), "impact": None}
    assert lists.row_ticks(first + 1) == {"hit": (None, None), "sync": 60, "window": (35, 50), "impact": 38}


@needs_game
def test_how_far_apart_a_throw_puts_the_two():
    """Seen in fights ([MOVES-AT], from 6, 9 and 12 units): Doc's throws 1, 3 and 5 end up 7.0 apart, 7 is at 8.5."""
    lists = ms.MoveLists((GAME / ms.LISTS).read_bytes())
    assert [lists.apart(10, m) for m in (1, 3, 5, 7)] == [7.0, 7.0, 7.0, 8.5]
    far = {lists.entry(c, m)[0] & 0xFFF: lists.apart(c, m) for c in range(1, ms.CORES + 1) for m in range(1, 21)
           if lists.has(c, m)}
    assert (len(far), sum(v == 8.5 for v in far.values())) == (162, 135)


@pytest.mark.parametrize("own, why", [
    ({"1": "motion/move-1.ffnymov"}, None),
    ({"1": "motion/move-2.ffnymov"}, "must be"),
    ({"125": "motion/move-125.ffnymov"}, "cannot"),
    ([], "object"),
])
def test_recipe_with_own_animations(own, why):
    problems = ms.problems({"version": 1, "own": own})
    assert (not problems) if why is None else any(why in p for p in problems)


@needs_game
def test_a_pack_with_an_own_throw_is_composed(tmp_path):
    pack = make_pack(tmp_path / "p", "V2IP_7A1A", "First")
    info = json.loads((pack / "install.json").read_text(encoding="utf-8"))
    info["ops"][0]["moves"] = {"version": 1, "own": {"1": ms.own_file(1)}}
    (pack / "install.json").write_text(json.dumps(info), encoding="utf-8")
    (pack / "motion").mkdir()
    thrower, thrown = (wave(75, seed=4), path_of(75, 0)), (wave(75, seed=5), path_of(75))
    (pack / ms.own_file(1)).write_bytes(mo.pack_move([thrower, thrown], hands=HANDS))
    data = tmp_path / "data"
    data.mkdir()
    got = content_compose.compose(data, GAME, [record(pack, "p", 1, 101)])
    assert got["applied"] == ["p"]
    own = viv.Archive(str(composed(data, ms.BANK_FILE)))
    bank = ms.Bank(*(own.read("wres1000.%s" % p) for p in ms.BANK_PARTS))
    stored = mo.read_move((pack / ms.own_file(1)).read_bytes())
    for name, length, (poses, path, impact) in zip(("N04F4_A", "N04F4_B"), (73, 85), [s[:3] for s in stored]):
        assert bank.u16(bank.records[name + "_s"] + 10) == length          # the move's own lengths
        want, want_path = mo.warp(poses, path, impact, 38, length)
        rest = [[0.0, 0.0, 0.0, 1.0]] * mo.BONES
        assert close(mo.sample(bank, name + "_s", rest), mo._continuous(want), 1e-3)
        assert max(abs(x - y) for p, q in zip(mo.sample_path(bank, name + "_t"), want_path)
                   for x, y in zip(p, q)) < 0.02
        keys = mo.hand_keys(bank, name + "_h")
        assert keys == warped(stored, name == "N04F4_B", 38, length)
        assert all(len(row) > 1 and row[-1][0] == length for row in keys)       # as the game's own lists
        for i in range(2):                      # the game writes its player into the 20 bytes before each list
            at = bank.pointers[bank.records[name + "_h"] + 12 + 4 * i]
            assert bytes(bank.data[at - 20:at]) == mo.HAND_PLAYER


# -- the hands ------------------------------------------------------------------------------------------------------

HANDS = [[[(0, 3), (20, 20)], [(0, 21)]], [[(0, 1)], [(0, 21), (40, 1), (60, 3)]]]


def warped(stored, thrown, impact, length):
    """The hands' keys the composed bank must hold: the file's own, as long as the game's move."""
    poses, _, own, hands = stored[thrown]
    return mo.held_hands(mo.warp_hands(hands, len(poses) - 1, own, impact, length), length)


def test_the_hands_travel_with_the_move_file():
    a, b = (wave(75, seed=2), path_of(75, 0)), (wave(75, seed=3), path_of(75))
    blob = mo.pack_move([a, b], impact=50, hands=HANDS)
    assert [g[3] for g in mo.read_move(blob)] == HANDS and len(blob) <= mo.MAX_MOVE_FILE
    assert [g[3] for g in mo.read_move(mo.pack_move([a, b], impact=50))] == [None, None]
    for bad in (blob[:-1], blob + b"\0"):
        with pytest.raises(mo.MotionError):
            mo.read_move(bad)
    for keys in ([[(1, 3)], [(0, 3)]], [[(0, 32)], [(0, 3)]], [[(0, 3), (0, 4)], [(0, 3)]], [[(0, 3), (75, 4)], [(0, 3)]],
                 [[(0, 3)]]):
        with pytest.raises(mo.MotionError):
            mo.pack_move([a], impact=50, hands=[keys])


def test_the_hands_keep_time_with_the_hit():
    assert mo.warp_hands([[(0, 3), (20, 1), (40, 3)], [(0, 3)]], 40, 20, 10, 60) == \
        [[(0, 3), (10, 1), (60, 3)], [(0, 3)]]
    for limb, hit, count in (("right hand", 28, 55), ("left hand", 3, 12), ("left foot", 9, 30), ("right hand", 1, 3)):
        keys = mo.strike_hands(limb, hit, count)
        assert mo.hand_problems(keys) == "" and all(r[-1][0] < count for r in keys)
    assert mo.held_hands([[(0, 3), (20, 1), (22, 3)], [(0, 3), (30, 3)]], 30) == \
        [[(0, 3), (16, 3), (20, 1), (22, 3), (30, 3)], [(0, 3), (30, 3)]]
    assert mo.held_hands([[(0, 3)], [(0, 3), (30, 1)]], 30) == [[(0, 3), (30, 3)], [(0, 3), (26, 3), (30, 1)]]
    left, right = mo.strike_hands("right hand", 28, 55)
    assert left == [(0, mo.FIST)] and max(s for s in right if s[0] <= 28)[1] == mo.FIST
    for keys in mo.throw_hands(40, 75) + mo.throw_hands(2, 5):
        assert mo.hand_problems(keys) == ""


@needs_game
def test_the_games_hand_shapes_are_read():
    shapes = mo.hand_shapes(viv.Archive(str(GAME / mo.HAND_ARCHIVE)).read(mo.HAND_FILE))
    assert [len(bones) for bones, _ in shapes] == [15, 15] and not set(shapes[0][0]) & set(shapes[1][0])
    assert all(abs(math.sqrt(sum(c * c for c in q)) - 1) < 1e-3 for _, poses in shapes for p in poses for q in p)
    frames = [[list(mo.IDENTITY)] * mo.BONES for _ in range(11)]
    mo.hold_hands(frames, shapes, [[(0, mo.FLAT), (10, mo.FIST)], [(0, mo.GRAB)]])
    (left, lp), (right, rp) = shapes
    assert close([[frames[0][b] for b in left]], [lp[mo.FLAT]], 1e-6)
    assert close([[frames[10][b] for b in left]], [lp[mo.FIST]], 1e-6)
    assert close([[frames[7][b] for b in right]], [rp[mo.GRAB]], 1e-6)
    lists, bank = ms.MoveLists((GAME / ms.LISTS).read_bytes()), \
        ms.Bank(*(viv.Archive(str(GAME / ms.BANKS)).read("wres010.%s" % p) for p in ms.BANK_PARTS))
    name = bank.motions[lists.places(10, len(bank.motions))[88][0]]
    keys = mo.hand_keys(bank, name + "_h")
    assert mo.hand_problems(keys) == ""


# -- own strikes ----------------------------------------------------------------------------------------------------

# a tiny skeleton: root, hip, then each limb two bones out (names as the fighter skeleton's)
SKELETON = [(-1, [0.0, 10.0, 0.0]), (0, [0.0, 0.0, 0.0]),
            (1, [2.0, 5.0, 0.0]), (2, [3.0, 0.0, 0.0]),        # left hand
            (1, [-2.0, 5.0, 0.0]), (4, [-3.0, 0.0, 0.0]),      # right hand
            (1, [1.0, -5.0, 0.0]), (6, [0.0, -5.0, 0.0]),      # left foot
            (1, [-1.0, -5.0, 0.0]), (8, [0.0, -5.0, 0.0])]     # right foot
NAMES = ["root", "hip", "L_arm1", "L_hand", "R_arm1", "R_hand", "L_leg1", "L_foot", "R_leg1", "R_foot"]


def jab(count=30, hit=14):
    """The right arm swings from the side to the front by ``hit``, stays a moment, and goes back."""
    poses = []
    for k in range(count):
        out = min(1.0, k / hit) if k <= hit + 2 else max(0.0, 1 - (k - hit - 2) / 8)
        pose = [list(mo.IDENTITY) for _ in NAMES]
        pose[4] = turn((0.0, 1.0, 0.0), math.pi / 2 * out * out)
        poses.append(pose)
    return poses, [[0.0, 10.0, 0.0]] * count


def test_positions_follow_the_bones():
    pose = [list(mo.IDENTITY) for _ in NAMES]
    where = mo.positions(SKELETON, pose, [0.0, 10.0, 0.0])
    assert where[5] == pytest.approx([-5.0, 15.0, 0.0])
    pose[4] = turn((0.0, 1.0, 0.0), math.pi / 2)                   # the right arm to the front (+z)
    assert mo.positions(SKELETON, pose, [1.0, 10.0, 0.0])[5] == pytest.approx([-1.0, 15.0, 3.0], abs=1e-9)


def test_a_strikes_limb_and_hit_are_found():
    poses, path = jab()
    limb, tick = mo.strike(SKELETON, NAMES, poses, path)
    assert limb == "right hand" and 13 <= tick <= 16
    assert mo.strike(SKELETON, NAMES, poses, path, 15)[0] == "right hand"
    blob = mo.pack_move([(wave(30), path)])
    assert mo.read_move(blob)[0][2] is None                       # a strike's hit is not guessed from the root


@needs_game
def test_the_games_strike_curves_are_read():
    from ffnycontent import moveset as ms
    bank = ms.Bank(*(viv.Archive(str(GAME / ms.BANKS)).read("wres010.%s" % p) for p in ms.BANK_PARTS))
    rest = [list(mo.IDENTITY)] * mo.BONES
    kinds = set()
    for name in ("N01D2AA_s", "N01F8AA_s", "N01B2AA_s"):
        group = bank.records[name]
        kinds |= {bank.u16(bank.pointers[group + 12 + 4 * i]) for i in range(bank.u16(group + 8))}
        poses = mo.sample(bank, name, rest)
        assert len(poses) == bank.u16(group + 10) + 1
        for a, b in zip(poses, poses[1:]):
            for qa, qb in zip(a, b):
                assert abs(math.sqrt(sum(c * c for c in qa)) - 1) < 1e-3
                assert abs(sum(x * y for x, y in zip(qa, qb))) > 0.8      # no jumps from tick to tick
    assert kinds >= {18, 19}


@needs_game
def test_hit_rows_give_a_strikes_window():
    from ffnycontent import moveset as ms
    lists = ms.MoveLists((GAME / ms.LISTS).read_bytes())
    assert lists.row_ticks(lists.entry(10, 54)[2])["hit"] == (9, 11)            # Doc's N01D2AA
    assert lists.row_ticks(lists.entry(10, 72)[2])["hit"] == (20, 22)


def test_strikes_may_have_own_animations_and_be_swapped_within_their_kind():
    from ffnycontent import moveset as ms
    assert [ms.own_kind(m) for m in (1, 20, 54, 56, 71, 73, 88, 93, 57, 74, 59, 76, 94, 100)] == \
        ["throw", "throw"] + ["strike"] * 6 + [None] * 6
    assert ms.problems({"version": 1, "own": {"55": "motion/move-55.ffnymov"}}) == []
    assert ms.problems({"version": 1, "swap": {"55": [10, 56]}}) == []
    assert any("another kind" in p for p in ms.problems({"version": 1, "swap": {"55": [10, 71]}}))


@needs_game
@pytest.mark.parametrize("move, name, length, hit", [(55, "N01F8AA", 54, 18), (89, "N1158AA", 61, 35)])
def test_a_pack_with_an_own_strike_is_composed(tmp_path, move, name, length, hit):
    from ffnycontent import moveset as ms
    pack = make_pack(tmp_path / "p", "V2IP_7A1A", "First")
    info = json.loads((pack / "install.json").read_text(encoding="utf-8"))
    info["ops"][0]["moves"] = {"version": 1, "own": {str(move): ms.own_file(move)}}
    (pack / "install.json").write_text(json.dumps(info), encoding="utf-8")
    (pack / "motion").mkdir()
    poses, path = wave(36, seed=6), [[0.0, 10.56, 0.1 * k] for k in range(36)]
    (pack / ms.own_file(move)).write_bytes(mo.pack_move([(poses, path)], impact=13))
    data = tmp_path / "data"
    data.mkdir()
    assert content_compose.compose(data, GAME, [record(pack, "p", 1, 101)])["applied"] == ["p"]
    own = viv.Archive(str(composed(data, ms.BANK_FILE)))
    bank = ms.Bank(*(own.read("wres1000.%s" % p) for p in ms.BANK_PARTS))
    assert bank.u16(bank.records[name + "_s"] + 10) == length                   # the move's own length
    want, want_path = mo.warp(poses, path, 13, hit, length)                     # the middle of its window
    rest = [[0.0, 0.0, 0.0, 1.0]] * mo.BONES
    assert close(mo.sample(bank, name + "_s", rest), mo._continuous(want), 1e-3)
    got = mo.sample_path(bank, name + "_t")
    assert max(abs(x - y) for p, q in zip(got, want_path) for x, y in zip(p, q)) < 0.02
    assert got[hit][2] == pytest.approx(1.3, abs=0.02)                          # the own hit's place


# -- an own Blazin --------------------------------------------------------------------------------------------------

@pytest.mark.parametrize("blazin, why", [
    ({"id": 4, "file": "motion/blazin.ffnymov"}, None),
    ({"id": 82, "file": "motion/blazin.ffnymov"}, "own Blazin"),
    ({"id": 4, "file": "motion/move-1.ffnymov"}, "own Blazin"),
    ({"id": "4", "file": "motion/blazin.ffnymov"}, "own Blazin"),
    ([], "own Blazin"),
])
def test_recipe_with_an_own_blazin(blazin, why):
    from ffnycontent import moveset as ms
    problems = ms.problems({"version": 1, "blazin": blazin})
    assert (not problems) if why is None else any(why in p for p in problems)
    if why is None:
        assert ms.own_blazin({"version": 1, "blazin": blazin}) == (4, ms.BLAZIN_OWN_FILE)


@needs_game
def test_blazin_rows_give_the_landing():
    from ffnycontent import moveset as ms
    lists = ms.MoveLists((GAME / ms.LISTS).read_bytes())
    attacker = lists.row_ticks(ms.BLAZIN_ROW + 8, other=True)       # Blazin 4: N06I6_A, N06I6_B
    victim = lists.row_ticks(ms.BLAZIN_ROW + 9, other=True)
    assert attacker["sync"] == victim["sync"]
    assert (victim["window"], victim["impact"]) == ((338, 410), 342)


@needs_game
def test_a_pack_with_an_own_blazin_is_composed(tmp_path):
    from ffnycontent import moveset as ms
    attacker, victim = (wave(120, seed=7), path_of(120, 0)), (wave(120, seed=8), path_of(120))
    first, pack = make_pack(tmp_path / "q", "V2IP_7A2A", "Second"), make_pack(tmp_path / "p", "V2IP_7A1A", "First")
    for folder in (first, pack):
        info = json.loads((folder / "install.json").read_text(encoding="utf-8"))
        info["ops"][0]["moves"] = {"version": 1, "blazin": {"id": 4, "file": ms.BLAZIN_OWN_FILE}}
        (folder / "install.json").write_text(json.dumps(info), encoding="utf-8")
        (folder / "motion").mkdir()
        (folder / ms.BLAZIN_OWN_FILE).write_bytes(mo.pack_move([attacker, victim]))
    data = tmp_path / "data"
    data.mkdir()
    # as a player's own pack plays: a number of five digits (unlimited.own_number), and a second fighter before it
    got = content_compose.compose(data, GAME, [record(pack, "p", 1, 91314), record(first, "q", 2, 101)])
    assert sorted(got["applied"]) == ["p", "q"], got
    assert not composed(data, ms.BANK_FILE).is_file()           # no own moves: no move bank
    assert composed(data, ms.BLAZIN_LIST).read_bytes() == b"FBZ1" + struct.pack("<3I", 2, 101, 91314)
    assert [f for f in got["files"] if "/bz" in f] == ["motion/bz0000.viv", "motion/bz0001.viv"]
    own = viv.Archive(str(composed(data, "motion/bz0001.viv")))
    game = viv.Archive(str(GAME / ms.BLAZIN_ARCHIVE))
    assert len(own.names()) == len(game.names())
    assert own.read("bz0001.mnl") == game.read("blazin.mnl")             # the same names, so the cameras match
    assert own.read("N0607_A.ord") == game.read("N0607_A.ord")           # every other Blazin is the game's
    stored = mo.read_move((pack / ms.BLAZIN_OWN_FILE).read_bytes())
    rest = [[0.0, 0.0, 0.0, 1.0]] * mo.BONES
    for name, (poses, path, impact) in zip(("N06I6_A", "N06I6_B"), [s[:3] for s in stored]):
        bank = ms.Bank(b"\1\0\0\0\0\0\0\0" + name.encode() + b".", own.read(name + ".ord"), own.read(name + ".orl"))
        assert bank.u16(bank.records[name + "_s"] + 10) == 421
        want, want_path = mo.warp(poses, path, impact, 342, 421)
        assert close(mo.sample(bank, name + "_s", rest), mo._continuous(want), 1e-3)
        assert max(abs(x - y) for p, q in zip(mo.sample_path(bank, name + "_t"), want_path)
                   for x, y in zip(p, q)) < 0.02
