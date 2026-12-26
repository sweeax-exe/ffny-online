"""Sample answers of GET /api/game/tournaments/{id} for the tests of src/hooks/tournament_bracket.c and
src/hooks/tournament_ui.inc: a double elimination of any size with its byes, single elimination, round robin.
The record format is the one the header of tournament_bracket.h describes."""


def seed_order(size):
    order = [1]
    while len(order) < size:
        n = len(order) * 2 + 1
        order = [x for s in order for x in (s, n - s)]
    return order


class Bracket:
    """matches: id -> dict(side, round, pos, label, next_win, next_lose, players [id or 0, id or 0], state, ...)."""

    def __init__(self, players, double=True):
        self.players = players
        size = 2
        while size < players:
            size *= 2
        self.m, self.key = {}, {}
        k = size.bit_length() - 1
        nid = [100]

        def add(side, rnd, pos, label):
            nid[0] += 1
            self.m[nid[0]] = dict(id=nid[0], side=side, round=rnd, pos=pos, label=label, next_win=0, next_lose=0,
                                  acct=[0, 0], sources=[], state='waiting', score=[0, 0], winner=0)
            self.key[(side, rnd, pos)] = nid[0]
        w = 'W' if double else 'S'
        for r in range(1, k + 1):
            for p in range(1, size // 2 ** r + 1):
                add(w, r, p, ('Winners' if double else 'Round') + ' round %d' % r if r < k else 'Winners final' if double else 'Final')
        lr = 2 * (k - 1) if double else 0
        for r in range(1, lr + 1):
            for p in range(1, size // 2 ** ((r + 1) // 2 + 1) + 1):
                add('L', r, p, 'Losers round %d' % r if r < lr else 'Losers final')
        if double:
            add('F', 1, 1, 'Grand final')
            add('F', 2, 1, 'Grand final reset')
        order = seed_order(size)
        for p in range(1, size // 2 + 1):
            m = self.at(w, 1, p)
            m['acct'] = [s if s <= players else 0 for s in order[2 * p - 2:2 * p]]
            m['sources'] = [('seed', a) for a in m['acct']]
        for (side, r, p), i in list(self.key.items()):
            m = self.m[i]
            if side == w:
                nxt = self.key.get((w, r + 1, (p + 1) // 2)) or (self.key[('F', 1, 1)] if double else 0)
                lose = 0
                if double and lr:
                    if r == 1:
                        lose = self.key[('L', 1, (p + 1) // 2)]
                    else:
                        n = size // 2 ** r
                        lose = self.key[('L', 2 * (r - 1), n + 1 - p)]
                elif double:
                    lose = self.key[('F', 1, 1)]
                m['next_win'], m['next_lose'] = nxt, lose
            elif side == 'L':
                q = p if r % 2 else (p + 1) // 2
                m['next_win'] = self.key.get(('L', r + 1, q)) or self.key[('F', 1, 1)]
            elif side == 'F' and r == 1:
                m['next_win'] = self.key[('F', 2, 1)]
        for i, m in sorted(self.m.items(), key=lambda kv: ('WSLF'.index(kv[1]['side']), kv[1]['round'], kv[1]['pos'])):
            for kind, to in (('win', m['next_win']), ('lose', m['next_lose'])):
                if to and not (m['side'] == 'F'):
                    self.m[to]['sources'].append((kind, i))
        # who can come at all: a match with one side only is a bye, with none an empty bye
        self.wins, self.loses = {}, {}
        for i, m in sorted(self.m.items(), key=lambda kv: ('WSLF'.index(kv[1]['side']), kv[1]['round'], kv[1]['pos'])):
            n = sum(1 for kind, x in m['sources'] if (kind == 'seed' and x) or (kind == 'win' and self.wins[x]) or
                    (kind == 'lose' and self.loses[x]))
            if m['side'] == 'F':
                n = 2
            self.wins[i], self.loses[i] = n >= 1, n >= 2
            if n < 2:
                m['state'] = 'bye'

    def at(self, side, r, p):
        return self.m[self.key[(side, r, p)]]

    def play(self, count, live=0):
        """Decides `count` matches in order (the better seed wins, every fourth an upset), then `live` run."""
        done, running = 0, 0
        for i, m in sorted(self.m.items(), key=lambda kv: ('WSLF'.index(kv[1]['side']), kv[1]['round'], kv[1]['pos'])):
            if m['side'] == 'F' and m['round'] == 2:
                continue
            if m['state'] == 'bye':
                a = m['acct'][0] or m['acct'][1]
                if a:
                    self._to(m['next_win'], a)
                continue
            if m['acct'][0] and m['acct'][1]:
                if done < count:
                    done += 1
                    w = 0 if (m['acct'][0] < m['acct'][1]) != (done % 4 == 0) else 1
                    m['state'], m['winner'], m['score'] = 'confirmed', w + 1, [2, done % 2] if w == 0 else [done % 2, 2]
                    self._to(m['next_win'], m['acct'][w])
                    self._to(m['next_lose'], m['acct'][1 - w])
                elif running < live:
                    running += 1
                    m['state'], m['score'] = 'live', [1, 0]
                else:
                    m['state'] = 'ready'
        return self

    def _to(self, to, account):
        if to:
            a = self.m[to]['acct']
            a[0 if not a[0] else 1] = account

    def text(self, status='running', name='Test Cup', me='accepted'):
        out = ['V\t1\t1800000000',
               'T\t7\t%s\t1799990000\t%d\t32\tdouble\t%s\t0\tnone\t0\t%s\tHost' % (status, self.players, me, name)]
        for a in range(1, self.players + 1):
            out.append('P\t%d\t%d\tin\t0\tPlayer %d' % (a, a, a))
        for m in self.m.values():
            out.append('\t'.join(str(x) for x in (
                'M', m['id'], m['side'], m['round'], m['pos'], m['label'], 3, m['state'], m['acct'][0], m['acct'][1],
                'Player %d' % m['acct'][0] if m['acct'][0] else '', 'Player %d' % m['acct'][1] if m['acct'][1] else '',
                m['score'][0], m['score'][1], m['winner'], m['next_win'], m['next_lose'],
                'eu' if m['state'] == 'live' else '', 'ABC234' if m['state'] == 'live' else '', 2)))
        return '\n'.join(out) + '\n'


def round_robin(players):
    ids = list(range(1, players + 1)) + ([0] if players % 2 else [])
    out, nid = ['V\t1\t1800000000'], 100
    n = len(ids)
    for r in range(n - 1):
        pos = 0
        for i in range(n // 2):
            a, b = ids[i], ids[n - 1 - i]
            if a and b:
                pos += 1
                nid += 1
                out.append('M\t%d\tR\t%d\t%d\tRound %d\t3\tconfirmed\t%d\t%d\tP%d\tP%d\t2\t1\t1\t0\t0\t\t\t3' % (nid, r + 1, pos, r + 1, a, b, a, b))
        ids = [ids[0], ids[-1]] + ids[1:-1]
    return '\n'.join(out) + '\n'
