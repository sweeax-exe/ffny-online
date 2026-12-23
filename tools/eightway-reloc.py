"""FFNY 8-Way: write the moved copies of every game function that addresses the fighter records or the match
set-up's per-slot tables.

    python tools/eightway-reloc.py <8-way folder>              write src/recomp/gen/eightway_reloc.c
    python tools/eightway-reloc.py <8-way folder> --list       print the functions to wrap (from a lift
                                                                 made WITHOUT the 8-way wrappers)

The last step of every lift (scripts/pipeline-state.py). Each function in tools/eightway-funcs.txt is wrapped in
recomp_manual.c, so the lifter keeps the game's own body as sub_X_gen. This reads those bodies and writes sub_X_8w copies.

What moves: the 4 fighter records (0x3B92E0, 0x12E8 each), to the 8-way block (EW_BASE):
  * every address inside them becomes EW_BASE + the same distance;
  * a loop over one field of every record ends at old end + field offset: in `cmp REG, imm` where REG steps by
    0x12E8 in the same function, that becomes EW_BASE + EW_GAME_SLOTS records + the offset. v1 caught only +0 and
    sub_001B0EC0's loop over +0xB38 never ended once the records moved (the crashes of 2026-12-08).
What does NOT move: the match set-up's per-slot tables (EW_TABLES in eightway.h). The game copies the set-up as one
block (sub_000871F0's rep movsd from 0x2E1030) and reads it through a pointer (sub_000D6EE0: +0x200, -464), so a
moved table goes stale (v4 did that: every binding 0, no attacks). They stay where they are for slots 0-3; an
INDEXED access (a register term + a table's first-entry address, in MEMxx(...) or an address put in a register)
goes through EW_IX, which keeps the address for slots 0-3 and anything that is not a slot index, and sends slots
4-7 to the table's extension in the 8-way block.
  * anything else is left alone; compares that look like a record-loop end whose register does not step, and
    table addresses used with a register in a form EW_IX does not cover, are listed.
Then it checks the whole lift: a function NOT wrapped that still addresses a region, or a wrapped one that no
longer does, stops the build with the names (a new FFNY Online build moved code around: regenerate the list with
--list and review it).
"""
import glob, os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
HEX = re.compile(r'\b0x0*([0-9A-Fa-f]+)(u?)\b')
FUNC = re.compile(r'^void (sub_[0-9A-F]{8})(_gen)?\(void\)\s*$')
CMP_RE = re.compile(r'/\* cmp (e[a-d]x|e[sd]i|ebp|esp), (0x[0-9A-Fa-f]+|\d+) ')
MEMBER_RE = re.compile(r'XM\((\w+),\s*0x([0-9A-Fa-f]+)u,\s*0x([0-9A-Fa-f]+)u,\s*0x([0-9A-Fa-f]+)u,\s*0x([0-9A-Fa-f]+)u\)')
TABLE_RE = re.compile(r'X\((\w+),\s*0x([0-9A-Fa-f]+)u,\s*0x([0-9A-Fa-f]+)u,\s*0x([0-9A-Fa-f]+)u,\s*EW_(\w+)\)')
OLD_SLOTS = 4


def regions(root):
    """[(name, old start, entry size, offset in the block)], the records first."""
    head = None
    for p in (os.path.join(root, 'src', 'hooks', 'eightway.h'), os.path.join(root, 'kit', 'src', 'hooks', 'eightway.h')):
        if os.path.exists(p):
            head = open(p, encoding='utf-8').read()
            break
    if head is None:
        sys.exit('eightway-reloc: eightway.h not found')
    recs = [('RECORDS', 0x3B92E0, 0x12E8, 0)]
    tabs = [(m.group(1), int(m.group(2), 16), int(m.group(3), 16), int(m.group(4), 16)) for m in TABLE_RE.finditer(head)]
    if len(tabs) != head.count('    X('):
        sys.exit('eightway-reloc: could not read every EW_TABLES entry in eightway.h')
    mems = [(m.group(1), int(m.group(2), 16), int(m.group(3), 16), int(m.group(4), 16), int(m.group(5), 16))
            for m in MEMBER_RE.finditer(head)]
    if len(mems) != head.count('    XM('):
        sys.exit('eightway-reloc: could not read every EW_MEMBERS entry in eightway.h')
    if not tabs:
        sys.exit('eightway-reloc: no EW_TABLES entries in eightway.h')
    spans = sorted((o, o + OLD_SLOTS * s, n) for n, o, s, _ in recs + tabs)
    for a, b in zip(spans, spans[1:]):
        if a[1] > b[0]:
            sys.exit('eightway-reloc: regions %s and %s overlap' % (a[2], b[2]))
    return recs, tabs, mems


def bodies(gen):
    """{name: (lines, is_gen)} for every generated function."""
    out = {}
    for path in sorted(glob.glob(os.path.join(gen, 'recomp_0*.c'))):
        lines = open(path, encoding='utf-8', errors='ignore').read().split('\n')
        i = 0
        while i < len(lines):
            m = FUNC.match(lines[i])
            if m:
                j = i + 1
                while j < len(lines) and lines[j] != '}':
                    j += 1
                out[m.group(1)] = (lines[i:j + 1], bool(m.group(2)))
                i = j
            i += 1
    return out


def split_comment(line):
    k = line.find('/*')
    return (line, '') if k < 0 else (line[:k], line[k:])


def steps(lines):
    """{register: set of constant steps it is increased by} in the function"""
    text, out = '\n'.join(lines), {}
    for m in re.finditer(r'\b(eax|ebx|ecx|edx|esi|edi|ebp) = \1 \+ (0x[0-9A-Fa-f]+|\d+);', text):
        out.setdefault(m.group(1), set()).add(int(m.group(2), 0))
    return out


def inside(regs, v):
    for r in regs:
        if r[1] <= v < r[1] + OLD_SLOTS * r[2]:
            return r
    return None


def loop_end(regs, v, reg, walk):
    """the region whose loop (REG stepping by its entry size) ends at v, else None"""
    for r in regs:
        end = r[1] + OLD_SLOTS * r[2]
        if end <= v < end + r[2] and r[2] in walk.get(reg, ()):
            return r
    return None


def compare_on(lines, i):
    """(register, value) of the `cmp REG, imm` on line i (or in the lifter's comment on the line after)"""
    for t in lines[i:i + 2]:
        m = CMP_RE.search(split_comment(t)[1])
        if m:
            return m.group(1), int(m.group(2), 0)
    return None


# Functions whose set-up table accesses stay exactly as the game has them (their record addresses still move):
#   sub_000871F0  the front end's set-up fill: 4 slots by nature (slots 4-7 come from the 8-way spawn), and its
#                 register terms are pointer arithmetic, not slot indexes (esi + 0x3B9278 writes 0x3B9288's block)
TABLE_SKIP = {'sub_000871F0'}

# Per-fighter loops that count to 4, raised to EW_GAME_SLOTS (reviewed one by one, 2026-12-08; with the default 4
# nothing changes). Not raised: sub_000D6EE0 (4 names for display: HUD stage), sub_001CF450 (fills 4-entry arrays
# on its stack: needs a look), sub_001B1070 / sub_001B1CA0 (not clear yet), and compares of states / the match type.
LOOP_RAISE = {
    'sub_001A4D90': {'esi'},   # the spawn loop
    'sub_001A8BC0': {'eax'},   # slot counter
    # NOT sub_001B3490 (2026-12-23): its `edi <= 4` walks the 5 animation layers of ONE fighter (ids from a 3-word list on
    # its stack for layers 2..4); raised, it read past the list and wrote layers 5..8 over the record (8 fighters: crash).
    'sub_001B3EA0': {'esi'},   # the next slot (slot + 1 < 4)
    'sub_001C1FF0': {'ebp'},   # slot counter over the characters
    # NOT sub_001C2400: its pointer walks are plain addresses; slots 4.. are done by eightway_char_moves (FUNC_SUBS)
    'sub_001AB2A0': {'ebx'},   # a weapon against every fighter (its list: EW_LIST9, FUNC_SUBS)
}

# Exact text in the code part of a function's lines, replaced (count checked): changes no general rule covers.
FUNC_SUBS = {
    # the pair tables' fill (sub_001B3EA0): clear 16 -> EW_PW^2 words each; [j][i] walks by a row; the outer loop over
    # the records ends at 4 records (a relative 0x4BA0, not an address)
    'sub_001B3EA0': [('ecx = 0x10;', 'ecx = EW_PW * EW_PW;', 2),
                     ('ebp = eax + eax * 4;', 'ebp = eax + eax * EW_PW;', 1),
                     ('ebp = ebp * 4 + 0x10;', 'ebp = ebp * 4 + EW_PW * 4u;', 1),
                     ('ebp = ebp + 0x10;', 'ebp = ebp + EW_PW * 4u;', 1),
                     ('_fb = (uint32_t)(0x4BA0)', '_fb = (uint32_t)((uint32_t)EW_GAME_SLOTS * 0x12E8u)', 1)],
    # a weapon against every fighter: sub_001C5B50 mode 9 lists all of them into 4 words of its stack -> 8 words in
    # the block (eightway_targets fills them all)
    # changing target: the next / previous fighter slot is (slot +- 1) & 3, so slot 4 could never be picked (only
    # targeted when it hit you, 2026-12-11): wrap over the slots the game walks
    'sub_001C99B0': [('ecx = ecx & 3;', 'ecx = EW_SWRAP(ecx);', 2)],
    'sub_001CF100': [('edx = edx & 3;', 'edx = EW_SWRAP(edx);', 4)],
    # the end of the AI load: slots 4.. get the AI of the slot they copy (eightway_ai_links), before the loop that
    # copies each CPU's AI parameters into its record reads them
    'sub_001B0EC0': [('MEM32(0x3C04A0) = ecx;', 'MEM32(0x3C04A0) = ecx; eightway_ai_links();', 1)],
    # is the fight decided? The game asks its 4 records one by one, written out; with more fighters eightway_decided()
    # asks all of them (2026-12-23: the match ended with fighters 5.. still standing)
    'sub_001A6750': [('SET_LO8(eax, MEM8(0x3B907E));',
                      'if (EW_WIDE) { eax = eightway_decided(); esp += 4; return; } SET_LO8(eax, MEM8(0x3B907E));', 1)],
    # somebody is out: the arena kind where several can go at once asks its 4 records one by one; the winner named is
    # whoever the last loser faced, who may be out himself with more fighters
    'sub_001A7140': [('eax = MEM32(0x3B9084);', 'if (EW_WIDE && eightway_fallers()) { esp += 4; return; } eax = MEM32(0x3B9084);', 1),
                     ('ebx = MEM32(ecx + 0x28);', 'ebx = EW_WINNER(esi, MEM32(ecx + 0x28));', 1)],
    # the round's time is over (teams: the side with more health): the hook stands after the function's esp -= 0x40
    'sub_001A6E40': [('edx = 0;', 'if (EW_WIDE) { eightway_time_up(MEM32(esp + 0x44)); esp += 0x44; return; } edx = 0;', 1)],
    # the result entry's winner / loser bits: 4 slots each, none for slots 4..
    'sub_001A6A80': [('SET_LO16(ebp, MEM16(esp + ebp * 2 + 0xC));', 'SET_LO16(ebp, EW_RBIT(ebp, MEM16(esp + ebp * 2 + 0xC)));', 2)],
    # the pads (eightway.h PADS): the AI writes its fighter's row through a base in ebx; rows 4.. start each step at rest
    'sub_001AD380': [('MEM32(eax + ebx + 4)', 'MEM32(EW_PADROW(eax + ebx) + 4)', 1),
                     ('eax = eax + ebx;', 'eax = EW_PADROW(eax + ebx);', 1),
                     ('eax = MEM32(0x3C03E0);', 'if (EW_WIDE) { eightway_pads_rest(); } eax = MEM32(0x3C03E0);', 1)],
    # what each fighter did last, [type][slot] x 5 words: slots 4.. have rows of their own (EW_HIST)
    'sub_001AD600': [('eax = eax + ecx * 4;', 'eax = EW_HIST(eax, ecx);', 1)],
    'sub_001AD660': [('ecx = eax + ecx * 4;', 'ecx = EW_HIST(eax, ecx);', 1)],
    'sub_001ADFE0': [('eax = esi + edi * 4;', 'eax = EW_HIST(esi, edi);', 1)],
    'sub_001AD260': [('ecx = 0x154;', 'if (EW_WIDE) { eightway_ai_rest(); } ecx = 0x154;', 1)],
    # start positions: the game has 4 a venue and match class
    'sub_001B2130': [('MEM32(esi + 0x48) = 0x42C80000;', 'if (EW_WIDE) { eightway_start_pos(esi); } MEM32(esi + 0x48) = 0x42C80000;', 1)],
    # opponent, partner and side of slots 4.. (after the game's own team part)
    'sub_001B3110': [('loc_001B3395: ;', 'loc_001B3395: ; if (EW_WIDE) { eightway_links(esi); }', 1)],
    # the characters' own moves of slots 4.. whose character an earlier slot has too
    'sub_001C2400': [('RECOMP_ABI_CALL(0x001C1FF0u, sub_001C1FF0);',
                      'RECOMP_ABI_CALL(0x001C1FF0u, sub_001C1FF0); if (EW_WIDE) { eightway_char_moves(); }', 1)],
    # a weapon's holder: 0..3 a fighter, 4.. the spectator of that number - 4. Held by a fighter of slots 4.. it hung on a
    # spectator's hand (or, without a crowd, on whatever memory was there: every PC another, a desync, 2026-12-24).
    # EW_HOLDER names him as one of 0..3 where the game only asks which kind it is
    'sub_000BA550': [('eax = MEM32(esi + 8);', 'eax = EW_HOLDER(esi);', 1), ('esi = MEM32(esi + 8);', 'esi = EW_HOLDER(esi);', 1)],
    'sub_000BA870': [('eax = MEM32(esi + 8);', 'eax = EW_HOLDER(esi);', 1)],
    'sub_000BAF90': [('eax = MEM32(esi + 8);', 'eax = EW_HOLDER(esi);', 1),
                     ('PUSH32(esp, 0x13);', 'PUSH32(esp, 0x13); eax = MEM32(esi + 8);', 1)],
    'sub_001AB2A0': [('eax = esp + 0x18;', 'eax = EW_LIST9(esp + 0x18);', 1),
                     ('esi = MEM32(esp + ebx * 4 + 0x18);', 'esi = MEM32(EW_LIST9(esp + 0x18) + ebx * 4);', 1)],
}

# Functions that address a region but must stay the game's own code (never wrapped; the check skips them):
#   sub_000C8820  the AI manager's skill per slot (match + 0x2DC44: 4 slot AIs of 0x890 bytes, then other members).
#                 It walks the CORE table; walked to n it wrote slot 4's skill 0x890 past the 4th AI, into the match
#                 object (+0x30454), every frame. Slots 4.. share their source's AI (eightway_ai_links).
#   sub_000B0A50  a bar of a HUD panel (eightway_hud.c): it reads the fight snapshot with the panel's number, which
#                 counts from 1, so panel 4 is no 5th fighter.
#   sub_00065540, sub_00065910  the match summary's columns and points: 4 columns.
KEEP_GAME = {'sub_000C8820', 'sub_000B0A50', 'sub_00065540', 'sub_00065910'}

# Functions whose loops over the fighters stay at 4 (record loop ends and table walker ends as the game has them;
# their record addresses still move):
#   sub_001A3D50  fills the fight snapshot at 0x340D3C (4 fighter entries of 0xC8 from +0x18, then the match part,
#                 then 4 weapon groups of 0x80 from +0x36C): walked to 5 the 5th weapon group landed on 0x3412A8, the
#                 TEXT MANAGER pointer (raw text keys everywhere, 2026-12-11) and fighter 5's entry on the match part
#                 (timer 00:00). The HUD reads 4 entries anyway.
NO_RAISE = {'sub_001A3D50'}

# Functions run from a host function of eightway.c that runs their moved copy on records 0-3, then 4-7: EW_BASE in
# them is g_ew_view.
VIEW_FUNCS = {'sub_001C5B50'}


# "Is he my team mate?": a record's own two team-mate pointers (+ 4, + 8) are compared with another record, always both.
# With 4 against 4 a fighter has three: the + 8 compare goes through EW_MATE(record, other) (eightway.h).
MATE_FUNCS = {'sub_001BCDD0', 'sub_001C24D0', 'sub_001C5B50', 'sub_001C5FC0', 'sub_001C6CD0', 'sub_001C9610',
              'sub_001C99B0', 'sub_001CD3A0', 'sub_001CEE50', 'sub_001CF100', 'sub_001D8B40', 'sub_001D8BD0'}
MATE_A = re.compile(r'_fa = \(uint32_t\)\(MEM32\((e\w\w) \+ 8\)\)(.*?); _fb = \(uint32_t\)\((e\w\w)\)')
MATE_B = re.compile(r'_fa = \(uint32_t\)\((e\w\w)\)(.*?); _fb = \(uint32_t\)\(MEM32\((e\w\w) \+ 8\)\)')


def mate_pass(lines, name):
    if name not in MATE_FUNCS:
        return lines, 0
    out, n = [], 0
    for l in lines:
        code, com = split_comment(l)
        code, a = MATE_A.subn(r'_fa = (uint32_t)(EW_MATE(\1, \3))\2; _fb = (uint32_t)(\3)', code)
        code, b = MATE_B.subn(r'_fa = (uint32_t)(\1)\2; _fb = (uint32_t)(EW_MATE(\3, \1))', code)
        n += a + b
        out.append(code + com)
    if not n:
        sys.exit('eightway-reloc: %s: no team-mate compare found (needs a look by hand)' % name)
    return out, n


def func_subs(lines, name):
    subs = FUNC_SUBS.get(name, [])
    out = list(lines)
    for old, new, count in subs:
        k = 0
        for i, l in enumerate(out):
            code, com = split_comment(l)
            if old in code:
                k += code.count(old)
                out[i] = code.replace(old, new) + com
        if k != count:
            sys.exit('eightway-reloc: %s: %r found %d times, expected %d (needs a look by hand)' % (name, old, k, count))
    return out, len(subs)


# The PAIR tables (eightway.h EW_PAIR): 0x3C04A8 (angle) and 0x3C04E8 (distance), [a * 4 + b] floats. Every access
# goes through EW_PAIR, and the row term of its index is widened: `X = A + B * 4` -> `* EW_PW`, a row index shifted
# `<< 2` -> `<< EW_PSH`, a row's byte offset `<< 4` -> `<< (EW_PSH + 2u)`. The index is traced back from the access
# (a few lines, straight code); a form the tracer does not know stops the tool. With 4 fighters all of it is the
# game's own arithmetic.
PAIR_LO, PAIR_HI = 0x3C04A8, 0x3C0528
PAIR_MANUAL = {'sub_001B3EA0': {'ebp'}}     # index registers set up by FUNC_SUBS
REGS = r'(eax|ebx|ecx|edx|esi|edi|ebp)'


def pair_trace(code, i, reg, elem, name):
    """widen the row term of reg's value at line i (code lines, changed in place); a message if it cannot"""
    units = 'elem' if elem else 'byte'
    cur = reg
    j = i - 1
    while j >= max(0, i - 30):
        c = code[j].strip()
        if not re.match(r'^(%s = |SET_LO(8|16)\(%s|SET_HI8\(%s)' % (cur, cur, cur), c):
            j -= 1
            continue
        if 'EW_PW' in c or 'EW_PSH' in c:
            return None                                   # done for an earlier access
        if units == 'byte' and c == '%s = %s << 2;' % (cur, cur):
            units = 'elem'
            j -= 1
            continue
        if units == 'byte' and c == '%s = %s << 4;' % (cur, cur):
            code[j] = code[j].replace('<< 4;', '<< (EW_PSH + 2u);')
            return None
        if units == 'elem':
            m = re.match(r'^%s = %s \+ %s \* 4;$' % (cur, REGS, REGS), c)
            if m:
                code[j] = code[j].replace(' * 4;', ' * EW_PW;')
                return None
            m = re.match(r'^%s = %s \+ %s;$' % (cur, REGS, REGS), c)
            if m:
                found = []
                for r in (m.group(1), m.group(2)):
                    k = j - 1
                    while k >= max(0, j - 30):
                        d = code[k].strip()
                        if re.match(r'^(%s = |SET_LO(8|16)\(%s)' % (r, r), d):
                            if d in ('%s = %s << 2;' % (r, r), '%s = %s << EW_PSH;' % (r, r)):
                                found.append(k)
                            break
                        k -= 1
                if len(found) != 1:
                    return 'line %d: %s (%d shifted operands)' % (j, c, len(found))
                code[found[0]] = code[found[0]].replace('<< 2;', '<< EW_PSH;')
                return None
        return 'line %d: %s (units %s)' % (j, c, units)
    return 'no definition of %s found' % cur


def pair_pass(lines, name):
    """(lines with the pair tables widened, number of accesses)"""
    code = [split_comment(l)[0] for l in lines]
    com = [split_comment(l)[1] for l in lines]
    n = 0
    for i in range(len(code)):
        vals = [int(m.group(1), 16) for m in HEX.finditer(code[i])]
        if not any(PAIR_LO <= v < PAIR_HI for v in vals):
            continue
        m = re.search(r'\b%s( \* 4)? \+ 0x0*3C0[45][0-9A-Fa-f]{2}u?\b' % REGS, code[i])
        if m and m.group(1) not in PAIR_MANUAL.get(name, set()):
            err = pair_trace(code, i, m.group(1), bool(m.group(2)), name)
            if err:
                sys.exit('eightway-reloc: %s: pair table index not understood: %s (needs a look by hand)' % (name, err))
        elif not m and not re.match(r'^\s*%s = 0x0*3C0[45][0-9A-Fa-f]{2}u?;$' % REGS, code[i]):
            sys.exit('eightway-reloc: %s: pair table access not understood: %s' % (name, code[i].strip()))
        code[i] = HEX.sub(lambda q: ('EW_PAIR(0x%Xu)' % int(q.group(1), 16)) if PAIR_LO <= int(q.group(1), 16) < PAIR_HI
                          else q.group(0), code[i])
        n += 1
    return [c + k for c, k in zip(code, com)], n

REG_TOKEN = re.compile(r'\b(eax|ebx|ecx|edx|esi|edi|ebp)\b')
MEM_INNER = re.compile(r'\b(MEM(?:8|16|32|64|F|D)?|SMEM(?:8|16|32))\(([^()]*)\)')
ASSIGN = re.compile(r'^(\s*)(eax|ebx|ecx|edx|esi|edi|ebp) = ([^;]*);(.*)$')


def table_of(tabs, v):
    """the table whose FIRST entry holds v (an indexed access names entry 0 + a field), else None"""
    for t in tabs:
        if t[1] <= v < t[1] + t[2]:
            return t
    return None


MEMS = []    # EW_MEMBERS as (name, absolute table address, size, ext, member offset), set in main()


def member_of(v):
    """an object member table whose entry 0 holds member offset v: as a table at its absolute address"""
    for name, off, abs_, size, ext in MEMS:
        if off <= v < off + size:
            return (name, abs_, size, ext)
    return None


def ix_expr(expr, tabs):
    """expr wrapped in EW_IX when it is a register term + one table first-entry address (added, not subtracted), or
    a register (the object) + a member table's offset"""
    if 'EW_IX(' in expr or not REG_TOKEN.search(expr):
        return expr, None
    found = []
    for m in HEX.finditer(expr):
        t = table_of(tabs, int(m.group(1), 16)) or member_of(int(m.group(1), 16))
        if t:
            pre = expr[:m.start()].rstrip()
            if pre.endswith('-'):
                return expr, None          # base - table address: a distance, not an access (sub_000871F0)
            found.append(t)
    if len(found) != 1:
        return expr, None
    t = found[0]
    return 'EW_IX(0x%Xu, 0x%Xu, 0x%Xu, %s)' % (t[1], t[2], t[3], expr.strip()), t


def table_pass(code, tabs):
    """(code with indexed table accesses through EW_IX, number of them)"""
    n = 0
    keep = []

    def mem(m):
        nonlocal n
        arg, t = ix_expr(m.group(2), tabs)
        if t:
            n += 1
        keep.append('%s(%s)' % (m.group(1), arg))
        return '\x00%d\x00' % (len(keep) - 1)
    work = code
    while True:
        new = MEM_INNER.sub(mem, work)
        if new == work:
            break
        work = new
    a = ASSIGN.match(work)
    if a and '\x00' not in a.group(3):
        rhs, t = ix_expr(a.group(3), tabs)
        if t:
            n += 1
            work = '%s%s = %s;%s' % (a.group(1), a.group(2), rhs, a.group(4))
    while '\x00' in work:
        work = re.sub(r'\x00(\d+)\x00', lambda m: keep[int(m.group(1))], work)
    return work, n


# Tables whose walking loops stay at 4 entries (no EW_IX step, no EW_TEND): their entries are not fighters.
#   S340D70  4 x 0xC8 the fight snapshot's fighter entries (sub_001A3D50 fills them; the match code and the HUD
#            walk them, beside 4-entry pointer arrays such as 0x39C1C8 in sub_000B5710): walked to n they read past
#            those arrays (timer / pause text missing with 5 fighters, 2026-12-10?). Indexed accesses keep EW_IX.
NO_WALK = {'S340D70'}


def walkers(lines, tabs):
    """{register: table} for pointers set to a table's entry-0 address (or an object + a member table's offset) and
    stepped by its entry size"""
    walk, out = steps(lines), {}
    for l in lines:
        c = split_comment(l)[0]
        m = re.search(r'\b(eax|ebx|ecx|edx|esi|edi|ebp) = 0x([0-9A-Fa-f]+);', c)
        t = table_of(tabs, int(m.group(2), 16)) if m else None
        if not m:
            m = re.search(r'\b(eax|ebx|ecx|edx|esi|edi|ebp) = (?:eax|ebx|ecx|edx|esi|edi|ebp) \+ 0x([0-9A-Fa-f]+);', c)
            t = member_of(int(m.group(2), 16)) if m else None
        if t and t[0] not in NO_WALK and t[2] in walk.get(m.group(1), ()) and t[2] > 1:
            out[m.group(1)] = t
    return out


# The match code that sets up each slot's fighter object (2026-12-09). Per function: the slot registers.
#  * the front end's per-slot data (a register + slot (* 4) + one of FE_SLOT_OFFS) is read for the slot copied:
#    EW_FE / EW_FEI (slots 0-3 unchanged; a slot with a fighter of its own reads its own data);
#  * `slot * 0xAD20 + this` (+ 0x540) lands on the 8-way fighter objects for slots 4..: EW_OBJ(...).
MATCH_SLOT_FUNCS = {'sub_0008B440': ('ebx', 'esi'), 'sub_00089310': ('ebp',)}

# Loops over the match's fighters that must include slots 4..: their reads of the count (register + 0xC) go through
# EW_MCOUNT (the 8-way count only for the match object set up for 4). Reviewed 2026-12-10: each of them touches no
# per-fighter array of the match object but the fighter pointers (this + 0x2B9C0). NOT raised (they also step the
# match's camera / HUD / targeting / result fields, which have 4 entries): sub_000898E0,
# sub_00089BC0, sub_00089F20, sub_0008BB00, sub_00087E20. (sub_00089310 was in this list: now raised, see below.)
COUNT_RAISE = {
    'sub_000891A0',    # Rematch: each fighter object put back to its start (its one loop)
    'sub_00086F40',    # per-frame update: subsystems once, then each fighter (sub_0009DEB0)
    'sub_00087840',    # each fighter, a corner offset by slot & 3
    'sub_00087980',    # each fighter (sub_0009E3C0)
    'sub_00088530',    # each fighter object's flags (+ the 0x340DBC table, a registered walker)
    'sub_000885B0',    # the same
    'sub_0008B440',    # per-slot set-up of the fighter objects, model loads
    'sub_00089310',    # fight unload: takes each fighter object out of the scene (slot 4's stayed in: the next fight
                       # load crashed in the scene code, 2026-12-11); its front-end byte (+0x128) is the source's
}
FE_SLOT_OFFS = (0xA8, 0x128, 0x148, 0x168, 0x188)


# Exact lines, each right after a label (within 4 lines), checked to be found exactly once.
# sub_001A4A30, the fight step: each step walks the fighters alternately forwards (ebx = 0 .. eax = 4, ebp = +1)
# and backwards (ebx = 3 .. -1, ebp = -1) for their movement / state update (sub_001A3310) and contacts: fighter 5
# stood frozen in state 0 at its spawn point (2026-12-10).
LINE_RULES = {
    'sub_001A4A30': [('loc_001A4BA8: ;', 'eax = 4;', 'eax = EW_GAME_SLOTS;'),
                     ('loc_001A4BBE: ;', 'ebx = 3;', 'ebx = EW_GAME_SLOTS - 1u;')],
}


def line_rules(lines, name):
    """(lines with LINE_RULES applied, count); a rule that does not fit this build stops the tool"""
    rules = LINE_RULES.get(name, [])
    out = list(lines)
    for label, old, new in rules:
        at = [i for i, l in enumerate(out) if split_comment(l)[0].strip() == label]
        if len(at) != 1:
            sys.exit('eightway-reloc: %s: label %r found %d times (needs a look by hand)' % (name, label, len(at)))
        hit = [i for i in range(at[0] + 1, min(at[0] + 5, len(out))) if split_comment(out[i])[0].strip() == old]
        if len(hit) != 1:
            sys.exit('eightway-reloc: %s: %r not found right after %s (needs a look by hand)' % (name, old, label))
        code, com = split_comment(out[hit[0]])
        out[hit[0]] = code.replace(old, new) + com
    return out, len(rules)


def match_rules(lines, name):
    """(lines with the match rules applied, count)"""
    if name in COUNT_RAISE:
        cnt, k = [], 0
        for line in lines:
            code, com = split_comment(line)
            new = re.sub(r'\bMEM32\((eax|ebx|ecx|edx|esi|edi|ebp) \+ 0xC\)(?!\s*(?:=[^=]|[-+|&^]=))',
                         lambda q: 'EW_MCOUNT(%s, MEM32(%s + 0xC))' % (q.group(1), q.group(1)), code)   # reads only
            k += new != code
            cnt.append(new + com)
        if k == 0:
            sys.exit('eightway-reloc: %s is in COUNT_RAISE but reads no count (needs a look by hand)' % name)
        lines = cnt
    if name not in MATCH_SLOT_FUNCS:
        return lines, (k if name in COUNT_RAISE else 0)
    slots, out, n = MATCH_SLOT_FUNCS[name], [], (k if name in COUNT_RAISE else 0)
    fe = '|'.join('0x%X' % o for o in FE_SLOT_OFFS)
    mul = {}
    for i, line in enumerate(lines):
        code, com = split_comment(line)
        m = re.match(r'^\s*(eax|ebx|ecx|edx|esi|edi|ebp) = \(uint32_t\)\(\(int32_t\)\1 \* \(int32_t\)0xAD20\);', code)
        if m:
            mul[m.group(1)] = i
        for r in slots:
            new = re.sub(r'\b((?:eax|ecx|edx|edi|esi|ebx) \+ )%s((?: \* 4)? \+ (?:%s))\b' % (r, fe),
                         lambda q: 'EW_FE(%s, %s) + EW_FEI(%s)%s' % (q.group(1)[:3], r, r, q.group(2)), code)
            if new != code:
                n += new.count('EW_FEI(') - code.count('EW_FEI(')
                code = new
        m = re.match(r'^(\s*)(eax|ebx|ecx|edx|esi|edi) = (eax|ebx|ecx|edx|esi|edi) \+ ebp( \+ 0x540)?;$', code)
        if m and m.group(3) in mul and i - mul[m.group(3)] <= 4:
            code = '%s%s = EW_OBJ(%s + ebp)%s;' % (m.group(1), m.group(2), m.group(3), m.group(4) or '')
            n += 1
        out.append(code + com)
    return out, n


def rewrite(lines, regs, name=''):
    """(new lines, record addresses, loop ends, table accesses). Only the code part of a line is touched."""
    recs, tabs, mems = regs
    fname = name
    lines, mr = match_rules(lines, name)
    lines, lr = line_rules(lines, name)
    lines, fr = func_subs(lines, name)
    lines, pr = pair_pass(lines, name)
    lines, mt = mate_pass(lines, name)
    out, n, ends, ix = [], 0, 0, mr + lr + fr + pr + mt
    walk = steps(lines)
    wk = walkers(lines, tabs) if name not in TABLE_SKIP else {}
    raise_regs = LOOP_RAISE.get(name, set())
    for i, line in enumerate(lines):
        code, com = split_comment(line)
        m = re.match(r'^(\s*)(eax|ebx|ecx|edx|esi|edi|ebp) = \2 \+ (0x[0-9A-Fa-f]+|\d+);$', code)
        if m and m.group(2) in wk and int(m.group(3), 0) == wk[m.group(2)][2]:
            t = wk[m.group(2)]          # a pointer walking a table: past its 4th entry it carries on in the extension
            out.append('%s%s = EW_IX(0x%Xu, 0x%Xu, 0x%Xu, %s + %s);%s' % (m.group(1), m.group(2), t[1], t[2], t[3],
                       m.group(2), m.group(3), com))
            ix += 1
            continue
        cmpv = compare_on(lines, i)
        wend = None                 # a loop walking a table that ends at its old end (+ field): the end moves too
        if cmpv and cmpv[0] in wk:
            t = wk[cmpv[0]]
            if t[1] + OLD_SLOTS * t[2] <= cmpv[1] < t[1] + OLD_SLOTS * t[2] + t[2]:
                wend = (t, cmpv[1])
        if wend and name in NO_RAISE:
            wend = None
        if wend:
            t, v = wend
            code2 = re.sub(r'\b0x0*%Xu?\b' % v, 'EW_TEND(0x%Xu, 0x%Xu, 0x%Xu, 0x%Xu)' % (t[1], t[2], t[3], v - t[1] - OLD_SLOTS * t[2]), code, count=1)
            if code2 != code:
                out.append(code2 + com)
                ix += 1
                continue
        if cmpv and cmpv[1] == 4 and cmpv[0] in raise_regs and '(uint32_t)(4)' in code:
            code = code.replace('_fb = (uint32_t)(4)', '_fb = (uint32_t)(EW_GAME_SLOTS)', 1)
            ix += 1
        cmpv = compare_on(lines, i)
        end_r = loop_end(recs, cmpv[1], cmpv[0], walk) if cmpv else None
        if name not in TABLE_SKIP:
            code, k = table_pass(code, tabs)
            ix += k

        def sub(m):
            nonlocal n, ends
            if m.start() > 0 and code[max(0, m.start() - 8):m.start()].endswith('EW_IX('):
                return m.group(0)
            v = int(m.group(1), 16)
            if end_r is not None and v == cmpv[1] and fname in NO_RAISE:
                n += 1
                return '(EW_BASE + 0x%Xu)' % (end_r[3] + v - end_r[1])     # 4 records, moved
            if end_r is not None and v == cmpv[1]:
                n += 1
                ends += 1
                name, old, size, off = end_r
                return '(EW_BASE + 0x%Xu + (uint32_t)EW_GAME_SLOTS * 0x%Xu)' % (off + v - old - OLD_SLOTS * size, size)
            r = inside(recs, v)
            if r is not None:
                n += 1
                return '(EW_BASE + 0x%Xu)' % (r[3] + v - r[1])
            return m.group(0)
        code = HEX.sub(sub, code)
        out.append(code + com)
    return out, n, ends, ix


def unsure(lines, regs, name=''):
    """record-loop-like ends whose register does not step; a set-up table address next to a register in an address
    that EW_IX did not take (a pointer walk or a neighbouring entry: fine with 4 fighters, needs a look for 5+)"""
    recs, tabs, mems = regs
    walk, out = steps(lines), []
    wk = walkers(lines, tabs) if name not in TABLE_SKIP else {}     # once per function
    for i in range(len(lines)):
        c = compare_on(lines, i)
        if c and split_comment(lines[i])[1] != '':
            for r in recs:
                end = r[1] + OLD_SLOTS * r[2]
                if end <= c[1] < end + r[2] and r[2] not in walk.get(c[0], ()):
                    out.append('cmp %s, 0x%X (end of %s?)' % (c[0], c[1], r[0]))
        if name in TABLE_SKIP:
            continue
        if c and c[0] in wk and split_comment(lines[i])[1] != '':
            t = wk[c[0]]
            end = t[1] + OLD_SLOTS * t[2]
            if c[1] > 0x10000 and not (end <= c[1] < end + t[2]):
                out.append('WARNING: %s walks %s but its loop compares it to 0x%X, not the table end: with more '
                           'than 4 fighters this loop may never end (the table may be longer than 4)' % (c[0], t[0], c[1]))
        code = split_comment(lines[i])[0]
        exprs = [m.group(2) for m in MEM_INNER.finditer(code)]
        a = ASSIGN.match(code)
        if a and 'MEM' not in a.group(3):
            exprs.append(a.group(3))
        for e in exprs:
            if 'EW_IX(' in e or not REG_TOKEN.search(e) or ix_expr(e, tabs)[1] or re.match(r'^\s*(\w+) \+ \S+$', e) and e.split()[0] in wk:
                continue
            for m in HEX.finditer(e):
                v = int(m.group(1), 16)
                for t in tabs:
                    if t[1] <= v < t[1] + OLD_SLOTS * t[2]:
                        out.append('%s+0x%X next to a register, kept as is: %s' % (t[0], v - t[1], code.strip()[:80]))
        if a and 'MEM' not in a.group(3) and not REG_TOKEN.search(a.group(3)) and a.group(2) not in wk:
            for m in HEX.finditer(a.group(3)):
                v = int(m.group(1), 16)
                for t in tabs:
                    if t[1] <= v < t[1] + OLD_SLOTS * t[2]:
                        out.append('%s+0x%X put in %s (a pointer walk?), kept as is' % (t[0], v - t[1], a.group(2)))
    return out


def touches(lines, regs, name=''):
    r = rewrite(lines, regs, name)
    return r[1] + r[3] > 0


def main():
    root = sys.argv[1]
    regs = regions(root)
    MEMS[:] = [(n_, off, abs_, size, ext) for n_, off, abs_, size, ext in regs[2]]
    gen = os.path.join(root, 'src', 'recomp', 'gen')
    if '--gen' in sys.argv:     # the lift's own folder, before it is published (scripts/pipeline-state.py)
        gen = sys.argv[sys.argv.index('--gen') + 1]
    funcs = bodies(gen)
    if not funcs:
        sys.exit('eightway-reloc: no generated code in %s' % gen)
    if '--list' in sys.argv:
        for name in sorted(k for k, (b, g) in funcs.items() if touches(b, regs, k)):
            print(name)
        return
    want = [l.split('#')[0].strip() for l in open(os.path.join(root, 'tools', 'eightway-funcs.txt'))]
    want = [w for w in want if w]
    problems = []
    for w in want:
        if w not in funcs or not funcs[w][1]:
            problems.append('%s: no generated body sub_X_gen (is it wrapped in recomp_manual.c?)' % w)
    for s in sorted(k for k, (b, g) in funcs.items() if k not in want and k not in KEEP_GAME and touches(b, regs, k)):
        problems.append('%s: addresses the records or indexes a set-up table but is not in tools/eightway-funcs.txt' % s)
    out = ['/* FFNY 8-Way: GENERATED by tools/eightway-reloc.py at build time. Do not edit; edit the tool. */',
           '#include "detmath/detmath_redirect.h"',
           '#define RECOMP_GENERATED_CODE',
           '#include "recomp/gen/recomp_funcs.h"',
           '#include "hooks/eightway.h"',
           '#include <math.h>', '']
    total = ends = ixs = 0
    for w in want:
        if w not in funcs:
            continue
        body, n, e, x = rewrite(funcs[w][0], regs, w)
        if n + x == 0 and w not in FUNC_SUBS:
            problems.append('%s: wrapped, but no longer addresses the records or indexes a set-up table' % w)
        total += n
        ends += e
        ixs += x
        for u in unsure(funcs[w][0], regs, w):
            print('eightway-reloc: %s: %s' % (w, u))
        body[0] = 'void %s_8w(void)' % w
        body.insert(2, '    EW_ENTER(0x%su);   /* the block exists before the first moved address; RECOMP_8WAY_GUARD */' % w[4:])
        out.append('/* %s: %d record address(es) moved, %d loop end(s), %d indexed table access(es) */' % (w, n, e, x))
        if w in VIEW_FUNCS:
            out += ['#undef EW_BASE', '#define EW_BASE g_ew_view   /* run on 4 records at a time (eightway_targets) */']
        out += body
        if w in VIEW_FUNCS:
            out += ['#undef EW_BASE', '#define EW_BASE g_ew_actors']
        out.append('')
    if problems:
        print('eightway-reloc: this FFNY Online build does not match the 8-way list:')
        for p in problems:
            print('  ' + p)
        sys.exit(1)
    path = os.path.join(gen, 'eightway_reloc.c')
    new = '\n'.join(out) + '\n'
    if not os.path.exists(path) or open(path, encoding='utf-8').read() != new:   # unchanged: keep the time
        open(path, 'w', encoding='utf-8', newline='\n').write(new)
    print('eightway-reloc: %d functions: %d record addresses moved (%d loop ends), %d indexed set-up table accesses '
          '(EW_IX, %d tables) -> %s' % (len(want), total, ends, ixs, len(regs[1]), path))


if __name__ == '__main__':
    main()
