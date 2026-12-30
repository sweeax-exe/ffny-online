# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 sweeax-exe (FFNY Online)
"""A fighter's own move list: single moves swapped for other moves of the same kind, from any stock fighter
(``docs/research/fighter-moveset.md``).

A fighter's moves are data. ``motion/main_all.dat`` holds, per character index (coreID - 1, 141 of them), a list of
130 entries by move id: the move's record (shared by every fighter) with its finishing flag, the place of its
animation in the fighter's own animation bank (``motion/wres_all.viv``: ``wresNNN``, NNN = coreID) and its first
hit-data row. A bank is a name list (``.mnl``) and an EAGL object (``.ord`` + ``.orl``) with five tracks per name
(``_d _f _h _s _t``: body root, face, hands, skeleton, position).

The game finds a playing animation's hit data by walking the list in move id order and comparing animation places
(``sub_001A7F30``), so the places must rise with the move ids. An animation cannot just be added at the end of a
bank: ``compose`` therefore lays the list out again, every move with its own animations in move id order, and
builds a bank that holds exactly those, copied from the banks they come from.

A pack holds only the recipe (``{"version": 1, "swap": {"16": [60, 11]}}``: move id 16 becomes move 11 of the
fighter with coreID 60), no game data: the player's own game files give the moves.
"""

import bisect
import hashlib
import struct

CORES = 141
ENTRIES = 130
LAST_MOVE = 124                 # the list's last move id; 125..129 are unused
ABSENT = 0xFFFF
ROW_BYTES = 39                  # a hit-data row (FZUI)
BLAZIN_IDS = frozenset(range(31, 35)) | frozenset(range(38, 42))    # played from the Blazin tables, not the list
TRACKS = ("_d", "_f", "_h", "_s", "_t")
VERSION = 1
MAX_MOTIONS = 999               # the game numbers an animation slot * 1000 + place
FIRST_BANK = 1000               # the own banks' numbers (wres1000 ...), clear of the 141 stock ones
LISTS, BANKS = "motion/main_all.dat", "motion/wres_all.viv"     # the game's own files
BANK_PARTS = ("mnl", "ord", "orl")
BANK_ALIGN = 128                # the archives' entries start at multiples of it, as the game's do

# The kinds of moves: a move may only be swapped for one of the same kind (the fighter starts, aims and ends moves
# of a kind the same way). The game's own lists use the same throws on all twenty grab moves, light or heavy, punch
# or kick, so those are one kind; a strike goes on a button of its own kind (each list entry has one animation and
# its own hit data, and the lists use many of them on more than one direction). (key, label, first id, last id)
KINDS = (
    ("grab", "Throws after a grab", 1, 20),
    ("punch", "Punches", 54, 56),
    ("kick", "Kicks", 71, 73),
    ("strong punch", "Strong punches", 88, 90),
    ("strong kick", "Strong kicks", 91, 93),
)
# The moves as the player makes them, in id order: the button pressed while holding, with the direction it is
# pressed with. (label, first id); five moves each, in the order of DIRECTIONS
GRAB_GROUPS = (("Quick grab, then punch", 1), ("Quick grab, then kick", 6),
               ("Strong grab, then punch", 11), ("Strong grab, then kick", 16))
DIRECTIONS = ("no direction", "right", "left", "up", "down")
# The strikes a player makes, which may be swapped or have an own animation: punch (54..56), kick (71..73), and with the modifier
# held strong punch (88..90) and strong kick (91..93), each with no direction, right and left (pressed in a fight;
# up and down played the right or left one, so the ids 57/58 and 74/75 are other inputs). One animation each; it
# hits with one hand or foot in a window of ticks (FZUI +0x30, +0x34).
STRIKE_GROUPS = (("Punch", 54), ("Kick", 71), ("Strong punch", 88), ("Strong kick", 91))
STRIKE_DIRECTIONS = DIRECTIONS[:3]


def own_kind(move):
    """"throw" or "strike" for a move that may have an own animation, else None."""
    if kind_of(move) == "grab":
        return "throw"
    for _, first in STRIKE_GROUPS:
        if first <= move < first + len(STRIKE_DIRECTIONS):
            return "strike"
    return None


class MovesetError(ValueError):
    """A move list that cannot be read, or a recipe that does not fit; the text is for the creator."""


def kind_of(move):
    """The kind (key) of a move id, or None when it cannot be swapped."""
    for key, _, lo, hi in KINDS:
        if lo <= move <= hi:
            return key
    return None


# -- motion/main_all.dat --------------------------------------------------------------------------------------

class MoveLists:
    """``main_all.dat`` read: each character's parameters and move list, and the shared records' names."""

    def __init__(self, blob):
        self.names, self.params, self.lists = [], [], []
        at = 0
        sections = []
        for tag in (b"WAZA", b"FZUI", b"NAME") * 2:
            body = self._chunk(blob, at, tag)
            sections.append(body)
            at += 8 + len(body)
        self.records = struct.unpack_from("<I", sections[0], 4)[0]
        self.hit_rows = struct.unpack_from("<I", sections[1], 4)[0]
        self._rows = sections[1]
        self._waza = sections[0]
        self._other_rows = sections[4]          # base00's motions (0..708), then each Blazin's A and B
        count = struct.unpack_from("<I", sections[2], 0)[0]
        base = 4 + 2 * count
        for off in struct.unpack_from("<%dH" % count, sections[2], 4):
            end = sections[2].index(b"\0", base + off)
            self.names.append(sections[2][base + off:end].decode("latin-1"))
        while at < len(blob):
            params = self._chunk(blob, at, b"WPAR")
            at += 8 + len(params)
            rows = self._chunk(blob, at, b"WWAZ")
            at += 8 + len(rows)
            if len(params) != 64 or len(rows) != 6 * ENTRIES:
                raise MovesetError("the move lists are not the game's")
            self.params.append(params)
            self.lists.append([struct.unpack_from("<3H", rows, 6 * i) for i in range(ENTRIES)])
        if len(self.lists) != CORES:
            raise MovesetError("the game's move file has %d fighters, not %d" % (len(self.lists), CORES))

    @staticmethod
    def _chunk(blob, at, tag):
        if blob[at:at + 4] != tag or at + 8 > len(blob):
            raise MovesetError("the game's move file is not as expected")
        size = struct.unpack_from("<I", blob, at + 4)[0]
        if at + 8 + size > len(blob):
            raise MovesetError("the game's move file is cut off")
        return blob[at + 8:at + 8 + size]

    def entry(self, core, move):
        if not 1 <= core <= CORES or not 1 <= move <= LAST_MOVE:
            raise MovesetError("no move %s of fighter %s" % (move, core))
        return self.lists[core - 1][move]

    def has(self, core, move):
        return move not in BLAZIN_IDS and self.entry(core, move)[0] != ABSENT

    def name(self, core, move):
        """The move's own name ("ROPE BURN"), "" when the game gives it none."""
        word = self.entry(core, move)[0]
        name = self.names[word & 0xFFF].strip() if word != ABSENT and (word & 0xFFF) < len(self.names) else ""
        return "" if name.lower() in ("", "no name") or (name[:1] == "N" and name[1:5].isalnum() and "_" in name) \
            else name

    def finishes(self, core, move):
        """Whether the move may knock an opponent out (the entry's flag)."""
        word = self.entry(core, move)[0]
        return word != ABSENT and bool(word & 0x8000)

    def places(self, core, count):
        """{move id: (first place, number of places)} of a fighter's animations, as the game's own walk assigns
        them (``sub_001A7F30``): a move whose list entry names an earlier move's place shares its animations."""
        rows = self.lists[core - 1]
        bounds = sorted({rows[m][1] for m in range(1, LAST_MOVE + 1) if self.has(core, m)} | {count})
        out = {}
        for m in range(1, LAST_MOVE + 1):
            if self.has(core, m):
                first = rows[m][1]
                if first >= count:
                    continue                    # the game's unused test fighters name places their banks lack
                out[m] = (first, bounds[bisect.bisect_right(bounds, first)] - first)
        return out

    def row_ticks(self, row, other=False):
        """The tick fields of a hit-data row (``FZUI``, 39 bytes, bit fields high bit first; one row an animation):
        {"hit": (first, last) tick a strike can hit (+0x30, +0x34), "sync": the grab's shared tick (+0x40),
        "window": (first, last) tick the thrown one is down (+0x50, +0x54), "impact": the tick the thrown one lands
        (+0x64)}; a field the row leaves empty is None."""
        rows = self._other_rows if other else self._rows
        raw = rows[8 + ROW_BYTES * row:8 + ROW_BYTES * (row + 1)]
        if len(raw) != ROW_BYTES:
            raise MovesetError("no hit row %d" % row)
        bits = int.from_bytes(raw, "big")

        def field(start, width):
            v = (bits >> (8 * ROW_BYTES - start - width)) & ((1 << width) - 1)
            return None if v >= 0x7FE else v
        return {"hit": (field(0, 11), field(11, 11)), "sync": field(44, 11), "window": (field(88, 11), field(99, 11)),
                "impact": field(124, 11)}

    def apart(self, core, move):
        """How far apart the game puts the two of a throw, face to face (``sub_001C44B0``, states 0x20 and 0x22; units).
        It moves them there in the throw's first moments, wherever they stood. Bits 125..156 of a ``WAZA`` record (32
        bytes, bit fields high bit first) are its flags; one with bits 116..118 goes on from another throw."""
        at = 12 + 4 * struct.unpack_from("<I", self._waza, 8)[0] + 32 * (self.entry(core, move)[0] & 0xFFF)
        bits = int.from_bytes(self._waza[at:at + 32], "big")
        return 8.5 if bits >> (255 - 156) & 0x1000 and not bits >> (255 - 118) & 7 else 7.0

    def hit_row(self, rows, place):
        """The hit-data row the game finds for an animation place (its walk, ``sub_001A7F30``), for the checks."""
        lower, previous = 0, 1
        for m in range(2, LAST_MOVE + 2):
            bound = rows[m][1] if m <= LAST_MOVE else 1000
            if place < bound:
                return rows[previous][2] + place - lower
            if bound > lower or (bound == lower and m <= LAST_MOVE and rows[m][0] != ABSENT):
                lower, previous = bound, m
        return None


# -- an animation bank ----------------------------------------------------------------------------------------

_EHDR = struct.Struct("<16sHHIIIIIHHHHHH")
_SHDR = struct.Struct("<10I")
_SYM = struct.Struct("<IIIBBH")
_PREFIXED = {22: 0x18, 23: 0x18, 25: 0x14}      # record types whose object starts before the record


def _align(n, a):
    return (n + a - 1) // a * a


class Bank:
    """One fighter's animations: the name list and, per name, the five tracks' records."""

    def __init__(self, mnl, ordinal, orl):
        count = struct.unpack_from("<I", mnl, 0)[0]
        self.motions = [x.decode("ascii") for x in mnl[8:].split(b".")[:count]]
        if len(self.motions) != count or not all(self.motions):
            raise MovesetError("an animation name list is not as expected")
        blob = ordinal + orl
        if blob[:4] != b"\x7fELF":
            raise MovesetError("an animation bank is not as expected")
        head = _EHDR.unpack_from(blob, 0)
        self.machine, self.flags = head[2], head[7]
        sections = [_SHDR.unpack_from(blob, head[6] + 40 * i) for i in range(head[12])]
        if [s[1] for s in sections] != [0, 1, 3, 3, 2, 9]:
            raise MovesetError("an animation bank has other sections than the game's")
        body = [blob[s[4]:s[4] + s[5]] for s in sections]
        self.data = body[1]
        self.tail = body[2], body[3], body[4]       # the two string tables and the symbols, kept as they are
        self.heads = sections
        symbols = [_SYM.unpack_from(body[4], i) for i in range(0, len(body[4]), 16)]
        roots = [s[1] for s in symbols if body[3][s[0]:].startswith(b"__AnimationBank:::")]
        if len(roots) != 1:
            raise MovesetError("an animation bank has no root")
        self.root = roots[0]
        self.pointers = {}
        for i in range(0, len(body[5]), 8):
            at, info = struct.unpack_from("<II", body[5], i)
            if info != 0x102:
                raise MovesetError("an animation bank has an unknown link")
            self.pointers[at] = self._u32(at)
        if any(not 0 <= v < len(self.data) for v in self.pointers.values()):
            raise MovesetError("an animation bank points outside itself")
        self.version = self._u32(self.root)
        self.slots = sorted(self.pointers)
        self.targets = sorted(set(self.pointers.values()) | {self.root})
        self.records = {}
        rows, names = self.pointers[self.root + 16], self.pointers[self.root + 20]
        for i in range(self._u32(self.root + 4)):
            at = self.pointers[names + 4 * i]
            name = self.data[at:self.data.index(b"\0", at)].decode("ascii")
            self.records[name] = self.pointers[rows + 4 * i]

    def _u32(self, at):
        return struct.unpack_from("<I", self.data, at)[0]

    def u16(self, at):
        return struct.unpack_from("<H", self.data, at)[0]

    def block_end(self, at):
        i = bisect.bisect_right(self.targets, at)
        return self.targets[i] if i < len(self.targets) else len(self.data)

    def links(self, lo, hi):
        return self.slots[bisect.bisect_left(self.slots, lo):bisect.bisect_left(self.slots, hi)]

    def graph(self, record):
        """Every block of data a track needs: the record and all it points at, {start: end}."""
        out, todo = {}, [record]
        while todo:
            at = todo.pop()
            if at in out:
                continue
            out[at] = end = self.block_end(at)
            todo += [self.pointers[s] for s in self.links(at, end)]
        return out

    def prefix(self, at, parents):
        """How many bytes before a record belong to it (an object the game builds in place)."""
        if at not in parents:
            return 0
        return _PREFIXED.get(struct.unpack_from("<H", self.data, at)[0], 0)


def build_bank(template, motions):
    """(mnl, ord, orl) of a bank with ``motions`` = [(Bank, animation name)] in this order. ``template`` gives the
    object's fixed parts. A name is the same animation in every fighter's bank that has it (checked over all 141),
    so the first one stands for all. It keeps its name: the game finds an animation's sounds by it
    (``audio/animtags.dat``)."""
    names, order, used = [name for _, name in motions], [], set()
    for bank, name in motions:
        if name not in used:
            used.add(name)
            order.append((bank, name))
    if not 0 < len(names) <= MAX_MOTIONS:
        raise MovesetError("a fighter can have at most %d animations" % MAX_MOTIONS)
    mnl = struct.pack("<2I", len(names), 0) + ".".join(names).encode("ascii") + b"."

    data, links = bytearray(64), []         # the game's banks start with an empty word; nothing points at 0
    placed = {}                             # (bank, block start) -> new offset
    todo = []

    def put(bank, start, end, pre):
        key = (id(bank), start)
        if key in placed:
            return
        lo = start - pre
        at = _align(len(data), 16) + lo % 16        # the block keeps its alignment
        data.extend(bytes(at - len(data)))
        data.extend(bank.data[lo:end])
        placed[key] = at + pre
        todo.append((bank, start, end, at + pre))

    records = {}
    for bank, name in order:
        for track in TRACKS:
            if name + track not in bank.records:
                raise MovesetError("the animation %s has no %s track" % (name, track))
            record = bank.records[name + track]
            blocks = bank.graph(record)
            # the curve objects: what a track's record lists (a track is a group record, type 15)
            kind, count = struct.unpack_from("<H6xH", bank.data, record)
            if kind != 15:
                raise MovesetError("the animation %s has an unknown track" % name)
            children = {bank.pointers[record + 12 + 4 * i] for i in range(count)}
            for start in sorted(blocks):
                put(bank, start, blocks[start], bank.prefix(start, children))
            records[name + track] = placed[(id(bank), record)]
    for bank, start, end, at in todo:
        for slot in bank.links(start, end):
            where = at + slot - start
            struct.pack_into("<I", data, where, placed[(id(bank), bank.pointers[slot])])
            links.append(where)

    table = sorted(records)
    strings = []
    for name in table:
        strings.append(len(data))
        data += name.encode("ascii") + b"\0"
    data += bytes(_align(len(data), 4) - len(data))
    arrays = []
    for values in ([records[n] for n in table], strings):
        arrays.append(len(data))
        for v in values:
            links.append(len(data))
            data += struct.pack("<I", v)
    data += bytes(_align(len(data), 16) - len(data))
    root = len(data)
    data += struct.pack("<6I", template.version, len(table), 0, 0, arrays[0], arrays[1])
    links += [root + 16, root + 20]
    data += bytes(_align(len(data) + 8, 64) - len(data))
    return (mnl,) + _object(template, bytes(data), root, links)


def _object(template, data, root, links):
    """The EAGL object around ``data``: (.ord, .orl), laid out as the game's banks are."""
    shstr, strs, syms = template.tail
    syms = bytearray(syms)
    for i in range(0, len(syms), 16):
        row = list(_SYM.unpack_from(syms, i))
        if strs[row[0]:].startswith(b"__AnimationBank:::"):
            row[1] = root
            _SYM.pack_into(syms, i, *row)
    rel = b"".join(struct.pack("<II", at, 0x102) for at in sorted(links, reverse=True))
    body, out, heads = [b"", data, shstr, strs, bytes(syms), rel], bytearray(64), []
    for old, blob in zip(template.heads, body):
        if old[1] == 0:
            heads.append(bytes(40))
            continue
        out += bytes(_align(len(out), 4) - len(out))
        head = list(old)
        head[4], head[5] = len(out), len(blob)
        heads.append(_SHDR.pack(*head))
        out += blob
    out += bytes(_align(len(out), 16) - len(out))
    _EHDR.pack_into(out, 0, b"\x7fELF\x01\x01\x01" + bytes(9), 1, template.machine, 1, 0, 0, len(out),
                    template.flags, 52, 0, 0, 40, 6, 2)
    split = 64 + len(data)
    out += b"".join(heads)
    return bytes(out[:split]), bytes(out[split:])


# -- the recipe -----------------------------------------------------------------------------------------------

def problems(moves):
    """What is wrong with a recipe ([] when nothing), in words for the creator. Needs no game files."""
    if not isinstance(moves, dict):
        return ["the moves must be an object"]
    out = []
    if moves.get("version") != VERSION or type(moves.get("version")) is not int:
        out.append("this Studio does not know the moves' version")
    for key in moves:
        if key not in ("version", "swap", "own", "blazin"):
            out.append("unknown entry \"%s\" in the moves" % str(key)[:24])
    own = moves.get("own", {})
    if not isinstance(own, dict):
        return out + ["the own animations must be an object"]
    for key, path in own.items():
        move = int(key) if isinstance(key, str) and key.isdigit() and str(int(key)) == key else -1
        if own_kind(move) is None:
            out.append("move %s cannot have an own animation" % str(key)[:8])
        elif path != own_file(move):
            out.append("move %d's animation must be %s" % (move, own_file(move)))
    blazin = moves.get("blazin")
    if blazin is not None and (not isinstance(blazin, dict) or set(blazin) != {"id", "file"}
                               or type(blazin["id"]) is not int or not 0 <= blazin["id"] < BLAZINS
                               or blazin["file"] != BLAZIN_OWN_FILE):
        out.append("the own Blazin must be {\"id\": 0..%d, \"file\": \"%s\"}" % (BLAZINS - 1, BLAZIN_OWN_FILE))
    swap = moves.get("swap", {})
    if not isinstance(swap, dict) or not (swap or own or blazin):
        return out + ["no move is swapped"]
    for key, source in swap.items():
        move = int(key) if isinstance(key, str) and key.isdigit() and str(int(key)) == key else -1
        if kind_of(move) is None:
            out.append("move %s cannot be swapped" % str(key)[:8])
            continue
        if not (isinstance(source, list) and len(source) == 2 and all(type(v) is int for v in source)):
            out.append("move %d names no fighter and move" % move)
            continue
        core, other = source
        if not 1 <= core <= CORES:
            out.append("move %d names an unknown fighter" % move)
        elif kind_of(other) != kind_of(move):
            out.append("move %d is swapped for a move of another kind" % move)
    return out


def own_file(move):
    """The pack's file with the own animation of a move (``motion.pack_move``)."""
    return "motion/move-%d.ffnymov" % move


def own_blazin(moves):
    """(Blazin id, pack path) of a valid recipe's own Blazin, or None."""
    b = moves.get("blazin")
    return (b["id"], b["file"]) if b else None


def own_moves(moves):
    """{move id: pack path} of a valid recipe's own animations."""
    return {int(k): v for k, v in moves.get("own", {}).items()}


def swaps(moves):
    """{move id: (coreID, move id)} of a valid recipe."""
    bad = problems(moves)
    if bad:
        raise MovesetError("moves: " + bad[0])
    return {int(k): tuple(v) for k, v in moves.get("swap", {}).items()}


def compose(lists, read_bank, core, swap, own=None):
    """The own move list and bank of a fighter that fights as ``core`` with ``swap`` = {move id: (core, move id)}.
    ``read_bank(core)`` gives a ``Bank``. ``own`` {move id: [(poses, root path, impact tick)] per animation of the
    move (a throw: the thrower's, then the thrown's)}: the creator's own animations, put over the move's
    (``motion.py``; a move sharing the same animations plays them too). The move keeps its hit data (damage, when
    the thrown one lands), so each own animation is timed to it: its landing on the move's, its end on the move's
    animation's end (``motion.warp``). Returns (parameters 64 B, list 780 B, (mnl, ord, orl))."""
    banks = {}

    def bank(c):
        if c not in banks:
            b = read_bank(c)
            banks[c] = b, lists.places(c, len(b.motions))
        return banks[c]

    own_bank = bank(core)[0]
    rows, motions, shared, named = [tuple(r) for r in lists.lists[core - 1]], [], {}, {}
    for move in range(1, LAST_MOVE + 1):
        if move in swap and not lists.has(core, move):
            raise MovesetError("this fighter has no move %d to swap" % move)
        source, other = swap.get(move, (core, move))
        b, places = bank(source)
        if other not in places:
            if move in swap:
                raise MovesetError("the fighter move %d is taken from does not have it" % move)
            rows[move] = (ABSENT, len(motions), rows[move][2])      # no move: no room, in the order
            continue
        word, _, hits = lists.entry(source, other)
        if move in swap:        # whether a move may finish the opponent belongs to the button, not to the throw
            word = word & 0x7FFF | lists.entry(core, move)[0] & 0x8000
        first, count = places[other]
        names = tuple(b.motions[first:first + count])
        named[move] = names
        key = (names, word & 0xFFF, hits)
        if key not in shared:
            shared[key] = len(motions)
            motions += [(b, n) for n in names]
        rows[move] = (word, shared[key], hits)
    for i in (0,) + tuple(range(LAST_MOVE + 1, ENTRIES)):
        rows[i] = (rows[i][0], 0, rows[i][2])
    files = build_bank(own_bank, motions)
    if own:
        from . import motion
        files_bank = Bank(*files)
        tracks = {}
        for move, actors in sorted(own.items()):
            if move not in named:
                raise MovesetError("this fighter has no move %d for an own animation" % move)
            if len(actors) > len(named[move]):
                raise MovesetError("move %d has %d animations, the own one %d" % (move, len(named[move]), len(actors)))
            first_row = rows[move][2]
            lengths = [files_bank.u16(files_bank.records[n + "_s"] + 10) for n in named[move]]
            impact = None
            if len(named[move]) > 1:            # a throw: the thrown one's landing
                impact = lists.row_ticks(first_row + 1)["impact"]
            else:                               # a strike: the middle of the ticks it can hit in
                lo, hi = lists.row_ticks(first_row)["hit"]
                if lo is not None and hi is not None and lo <= hi:
                    impact = (lo + hi + 1) // 2
            for name, length, (poses, path, own_impact, hands) in zip(named[move], lengths, actors):
                if hands:
                    hands = motion.held_hands(motion.warp_hands(hands, len(poses) - 1, own_impact, impact, length), length)
                poses, path = motion.warp(poses, path, own_impact, impact, length)
                tracks.update(motion.move_tracks(name, poses, path, hands))
        data, links = motion.rewrite(files_bank, tracks)
        files = (files[0],) + _object(files_bank, data, files_bank.root, links)
    return lists.params[core - 1], b"".join(struct.pack("<3H", *r) for r in rows), files


# -- the side files the game reads (src/hooks/fighter_moves.c) ------------------------------------------------

def own(read, core, swap, animations=None):
    """``compose`` from the player's own files: ``read(path, entry)`` gives a game file (entry "") or an archive's
    entry as bytes."""
    return compose(MoveLists(read(LISTS, "")),
                   lambda c: Bank(*(read(BANKS, "wres%03d.%s" % (c, part)) for part in BANK_PARTS)), core, swap,
                   animations)


def output(moves, build_archive):
    """The two files the game reads next to its own (src/hooks/fighter_moves.c) for [(fighter number, coreID,
    parameters, list, bank files)]: {path: bytes}, the same for the same fighters in any order. ``build_archive``:
    ``viv.build_archive``."""
    entries, files = [], []
    for number, (fighter, core, params, rows, parts) in enumerate(sorted(moves, key=lambda m: m[0]), FIRST_BANK):
        entries.append((fighter, core, number, params, rows))
        files += [("wres%03d.%s" % (number, part), data) for part, data in zip(BANK_PARTS, parts)]
    return {SIDE_FILE: side_file(entries), BANK_FILE: build_archive(files, align=BANK_ALIGN)}


# -- an own Blazin ---------------------------------------------------------------------------------------------
#
# The game loads the Blazins of the four fighters of a match from motion/blazin.viv (sub_000A0C40, set name
# "blazin" at 0x2A0CCC: "motion/<set>.viv", "<set>.mnl", "<name>.ord/.orl"; Blazin k = names 2k (attacker, _A) and
# 2k + 1 (the one it is done to, _B)), into the global motions 709 + n; their hit rows are the second FZUI's
# 709 + n (the B row has the landing, +0x64). A fighter with an own Blazin gets an archive of its own,
# motion/bzNNNN.viv (NNNN its place in ownblazins.dat): the game's Blazins with its own one's two animations
# rewritten, and the game is given its set name when the fighter is in the match (src/hooks/fighter_moves.c).

BLAZINS = 82
BLAZIN_ROW = 709
BLAZIN_ARCHIVE = "motion/blazin.viv"
BLAZIN_OWN_FILE = "motion/blazin.ffnymov"       # the pack's own Blazin (``motion.pack_move``: attacker, done to)


def blazin_set(index):
    """The set name of an own Blazin archive: as long as "blazin" (the game's string has that room)."""
    return "bz%04d" % index


def blazin_file(index):
    return "motion/%s.viv" % blazin_set(index)


def blazin_names(mnl):
    count = struct.unpack_from("<I", mnl, 0)[0]
    names = [x.decode("ascii") for x in mnl[8:].split(b".")[:count]]
    if len(names) != count or count != 2 * BLAZINS:
        raise MovesetError("the game's Blazin list is not as expected")
    return names


def blazin_files(archive, lists, blazin, animations):
    """{name: (.ord, .orl)}: the two animations of Blazin ``blazin`` rewritten to the fighter's own. ``archive``:
    the player's ``motion/blazin.viv`` (names(), read(entry)); ``animations``: ``motion.read_move``'s [(poses, root
    path, landing tick, hands)] (the attacker's, then the one it is done to), each timed to the Blazin: the own landing on
    its B row's, the end on each animation's own length."""
    from . import motion
    if len(animations) != 2:
        raise MovesetError("an own Blazin needs two animations (the attacker and the one it is done to)")
    by_lower = {n.lower(): n for n in archive.names()}
    names = blazin_names(archive.read(by_lower["blazin.mnl"]))
    impact = lists.row_ticks(BLAZIN_ROW + 2 * blazin + 1, other=True)["impact"]
    own = {}
    for name, (poses, path, own_impact, hands) in zip(names[2 * blazin:2 * blazin + 2], animations):
        files = [archive.read(by_lower[(name + p).lower()]) for p in (".ord", ".orl")]
        bank = Bank(struct.pack("<II", 1, 0) + name.encode("ascii") + b".", *files)
        length = bank.u16(bank.records[name + "_s"] + 10)
        if hands:
            hands = motion.held_hands(motion.warp_hands(hands, len(poses) - 1, own_impact, impact, length), length)
        poses, path = motion.warp(poses, path, own_impact, impact, length)
        data, links = motion.rewrite(bank, motion.move_tracks(name, poses, path, hands))
        own[name.lower()] = tuple(_object(bank, data, bank.root, links))
    return own


BLAZIN_LIST = "motion/ownblazins.dat"   # whose archives they are: the game uses, and prints for its fight files,
#   exactly the archives of this list (src/hooks/fighter_moves.c, netplay.c)


def blazin_output(blazins, archive, build_archive):
    """The files of the own Blazins [(fighter number, ``blazin_files``)]: {path: bytes}, the same for the same
    fighters in any order. ``ownblazins.dat`` is "FBZ1", the count and the fighters' numbers in order; the k-th
    one's archive is ``blazin_file(k)`` (a player's own fighter has a number of five digits, more than the set name
    has room for), the game's Blazins with the fighter's own files in place of theirs."""
    blazins = sorted(blazins, key=lambda b: b[0])
    game = [(entry, archive.read(entry)) for entry in archive.names()]
    out = {BLAZIN_LIST: b"FBZ1" + struct.pack("<%dI" % (len(blazins) + 1), len(blazins), *(f for f, _ in blazins))}
    for index, (_, own) in enumerate(blazins):
        entries = [(blazin_set(index) + ".mnl", data) for entry, data in game if entry.lower() == "blazin.mnl"]
        for entry, data in game:
            stem, _, ext = entry.lower().rpartition(".")
            if entry.lower() == "blazin.mnl":
                continue
            if stem in own and ext in ("ord", "orl"):
                data = own[stem][0 if ext == "ord" else 1]
            entries.append((entry, data))
        out[blazin_file(index)] = build_archive(entries, align=BANK_ALIGN)
    return out


SIDE_FILE = "motion/ownmoves.dat"
BANK_FILE = "motion/wres_own.viv"       # as long as "motion/wres_all.viv", whose name the game's loader is given
_ENTRY = struct.Struct("<4I")


def side_file(entries):
    """``ownmoves.dat``: [(fighter number, coreID it fights as, bank number, parameters, list)]."""
    body = b"".join(_ENTRY.pack(fighter, core, number, 0) + params + rows
                    for fighter, core, number, params, rows in sorted(entries, key=lambda e: e[0]))
    return b"FMV1" + struct.pack("<I", len(entries)) + hashlib.sha256(body).digest()[:8] + body
