"""FFNY 8-Way: check that every moved copy (src/recomp/gen/eightway_reloc.c) is the game's own code when 4 fighters are set.

    python tools/eightway-check.py <8-way folder>

Each sub_X_8w is read back with every 8-way macro at its 4-fighter value (EW_IX(..., a) -> a, EW_PAIR(v) -> v,
EW_PW -> 4, the records back at 0x3B92E0, ...) and compared line by line with the generated sub_X_gen. Any line that
differs is printed; exit 1 if any. Run after tools/eightway-reloc.py.
"""
import glob, os, re, sys

OLD, STRIDE = 0x3B92E0, 0x12E8
HEX = re.compile(r'\b(0x[0-9A-Fa-f]+|\d+)u?\b')


def unwrap(s, name, fn):
    """replace every name(args...) (balanced parentheses) by fn(list of args)"""
    while True:
        k = s.find(name + '(')
        if k < 0:
            return s
        if k > 0 and (s[k - 1].isalnum() or s[k - 1] == '_'):
            j = s.find(name + '(', k + 1)
            if j < 0:
                return s
            k = j
        i, depth, args, cur = k + len(name) + 1, 1, [], ''
        while depth:
            ch = s[i]
            if ch == '(':
                depth += 1
            elif ch == ')':
                depth -= 1
                if depth == 0:
                    break
            if ch == ',' and depth == 1:
                args.append(cur)
                cur = ''
            else:
                cur += ch
            i += 1
        args.append(cur)
        s = s[:k] + fn([a.strip() for a in args]) + s[i + 1:]


def norm4(s):
    s = s.replace(' eightway_ai_links();', '')   # sub_001B0EC0: a host call added (slots 4.. only)
    s = re.sub(r'if \(EW_WIDE\) \{ eightway_\w+\(\w*\); \} ?', '', s)       # host calls for slots 4.. (FUNC_SUBS)
    s = unwrap(s, 'EW_HIST', lambda a: '%s + %s * 4' % (a[0], a[1]))
    s = s.replace('EW_PADROW(eax + ebx) + 4', 'eax + ebx + 4')
    s = unwrap(s, 'EW_MATE', lambda a: 'MEM32(%s + 8)' % a[0])
    s = s.replace('if (EW_WIDE && eightway_fallers()) { esp += 4; return; } ', '')
    s = s.replace('if (EW_WIDE) { eightway_time_up(MEM32(esp + 0x44)); esp += 0x44; return; } ', '')
    s = unwrap(s, 'EW_WINNER', lambda a: a[1])
    s = unwrap(s, 'EW_RBIT', lambda a: a[1])
    s = unwrap(s, 'EW_PADROW', lambda a: a[0])
    s = unwrap(s, 'EW_FE', lambda a: a[0])
    s = unwrap(s, 'EW_FEI', lambda a: a[0])
    s = unwrap(s, 'EW_SWRAP', lambda a: '%s & 3' % a[0])
    s = unwrap(s, 'EW_IX', lambda a: a[3])
    s = unwrap(s, 'EW_TEND', lambda a: '0x%X' % (int(a[0].rstrip('u'), 16) + 4 * int(a[1].rstrip('u'), 16) + int(a[3].rstrip('u'), 16)))
    s = unwrap(s, 'EW_OBJ', lambda a: a[0])
    s = unwrap(s, 'EW_SRC', lambda a: a[0])
    s = unwrap(s, 'EW_MCOUNT', lambda a: a[1])
    s = unwrap(s, 'EW_PAIR', lambda a: a[0])
    s = s.replace('MEM32(EW_LIST9(esp + 0x18) + ebx * 4)', 'MEM32(esp + ebx * 4 + 0x18)')   # sub_001AB2A0, the same sum
    s = unwrap(s, 'EW_LIST9', lambda a: a[0])
    s = s.replace('if (EW_WIDE) { eax = eightway_decided(); esp += 4; return; } ', '')   # sub_001A6750, > 4 only
    s = re.sub(r'\(EW_BASE \+ 0x([0-9A-F]+)u \+ \(uint32_t\)EW_GAME_SLOTS \* 0x12E8u\)',
               lambda m: '0x%X' % (OLD + int(m.group(1), 16) + 4 * STRIDE), s)
    s = re.sub(r'\(EW_BASE \+ 0x([0-9A-F]+)u\)', lambda m: '0x%X' % (OLD + int(m.group(1), 16)), s)
    s = s.replace('(uint32_t)EW_GAME_SLOTS * 0x12E8u', '0x4BA0')
    s = s.replace('EW_GAME_SLOTS - 1u', '3').replace('EW_GAME_SLOTS', '4')
    s = s.replace('EW_PW * EW_PW', '0x10').replace('EW_PW * 4u', '0x10').replace('* EW_PW', '* 4')
    s = s.replace('<< (EW_PSH + 2u)', '<< 4').replace('<< EW_PSH', '<< 2')
    return s


def canon(s):
    s = s.split('/*')[0].strip()
    return HEX.sub(lambda m: '%d' % int(m.group(1), 0), s)


def bodies(path_glob, suffix):
    out = {}
    for p in sorted(glob.glob(path_glob)):
        lines = open(p, encoding='utf-8', errors='ignore').read().split('\n')
        i = 0
        while i < len(lines):
            m = re.match(r'^void (sub_[0-9A-F]{8})%s\(void\)\s*$' % suffix, lines[i])
            if m:
                j = i + 1
                while lines[j] != '}':
                    j += 1
                out[m.group(1)] = lines[i + 1:j]
                i = j
            i += 1
    return out


def main():
    root = sys.argv[1]
    gen = bodies(os.path.join(root, 'src', 'recomp', 'gen', 'recomp_0*.c'), '_gen')
    moved = bodies(os.path.join(root, 'src', 'recomp', 'gen', 'eightway_reloc.c'), '_8w')
    bad = 0
    for name, body in sorted(moved.items()):
        g = gen.get(name)
        if g is None:
            print('%s: no sub_X_gen in the lift' % name)
            bad += 1
            continue
        b = [l for l in body if 'EW_ENTER(' not in l]
        if len(b) != len(g):
            print('%s: %d lines, the game has %d' % (name, len(b), len(g)))
            bad += 1
            continue
        for x, y in zip(b, g):
            if canon(norm4(x)) != canon(y):
                print('%s:\n   8w: %s\n  gen: %s' % (name, x.strip()[:150], y.strip()[:150]))
                bad += 1
                break
    print('eightway-check: %d functions, %d differ from the game with 4 fighters' % (len(moved), bad))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
