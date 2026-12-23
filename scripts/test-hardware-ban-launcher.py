#!/usr/bin/env python3
"""The hardware ban end to end in the launcher, against a local account service, on a new data root.

    python tools/defjam-mcp/dj.py lock run -- python scripts/test-hardware-ban-launcher.py --accounts <accounts.exe>

Uses scripts/test-password-launcher.py's launcher and service. The launcher talks to the service through a small proxy
here that keeps the PC facts it sends in memory (they are hashes; never printed). Another account, banned with its PCs,
is then given the same hardware under another "pc", as after a new Windows. Steps, one picture each:

  signin     a player signs in: this PC's values arrive, are kept keyed, and the banned PC is recognised (a lead)
  saved-on   hardware-ban-enabled exists: the saved sign-in is refused with the service's sentence
  signin-on  so is a new sign-in
  signin-off, saved-off  the file is gone: signing in and the saved sign-in work again
  saved-vm   vm-block-enabled exists and the proxy says "VirtualBox" for the game: refused with that sentence

Prints one JSON line per step (how many values, never which).
"""
import argparse
import datetime
import http.server
import importlib.util
import json
from pathlib import Path
import sys
import threading
import urllib.error
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('pw_launcher', ROOT / 'scripts/test-password-launcher.py')
pw = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pw)
UA = {'User-Agent': 'FFNY-Online-Launcher/1', 'Content-Type': 'application/json'}
SENT = []       # (path, body) of the requests that name a PC
FAKE = {}       # put into those requests on their way


def call(port, method, path, body=None, headers=UA):
    req = urllib.request.Request('http://127.0.0.1:%d%s' % (port, path), method=method, data=body, headers=headers)
    try:
        with urllib.request.urlopen(req, timeout=20) as r:
            return r.status, r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.read()


def proxy(port, service):
    class Handler(http.server.BaseHTTPRequestHandler):
        def forward(self):
            body = self.rfile.read(int(self.headers.get('Content-Length') or 0))
            if b'"pc"' in body:
                SENT.append((self.path, json.loads(body)))
                if FAKE:
                    body = json.dumps({**SENT[-1][1], **FAKE}).encode()
            keep = {k: v for k, v in self.headers.items() if k in ('User-Agent', 'Content-Type', 'Authorization')}
            try:
                status, answer = call(service, self.command, self.path, body or None, keep)
            except OSError:
                return              # nothing sent: the launcher sees no service
            try:
                self.send_response(status)
                self.send_header('Content-Length', str(len(answer)))
                self.end_headers()
                self.wfile.write(answer)
            except OSError:         # the launcher closed first
                pass
        do_GET = do_POST = do_DELETE = forward

        def log_message(self, *_):
            pass
    server = http.server.ThreadingHTTPServer(('127.0.0.1', port), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--accounts', type=Path, required=True)
    ap.add_argument('--out', type=Path, default=ROOT / 'logs' / 'hw-launcher')
    a = ap.parse_args()
    run = (a.out / ('run-' + datetime.datetime.now().strftime('%Y%m%d-%H%M%S'))).resolve()
    (run / 'data' / 'logs').mkdir(parents=True)
    port = pw.free_port(28600)
    front = pw.free_port(port + 2)
    (run / 'net-key').write_text('0123456789abcdef0123456789abcdef')
    # without a key the service keeps no hashes; the helper starts it without one
    real = pw.subprocess.Popen
    pw.subprocess.Popen = lambda args, **kw: real(args + ['-net-key-file', str(run / 'net-key')] if '-internal-listen' in args else args, **kw)
    switch = run / 'hardware-ban-enabled'
    ok = True

    def step(name, extra, check):
        nonlocal ok
        code, text, png = pw.launcher(run, front, name, 130, extra)
        good, why = check(text)
        ok = ok and bool(good and png)
        print(json.dumps({'step': name, 'ok': bool(good and png), 'exit': code, 'picture': str(png), 'why': why}))
        for line in text.splitlines():
            if '[ACCOUNT] ' in line or '[ANTICHEAT] hardware' in line:
                print('   ' + line.strip())

    def internal(method, path, body=None):
        return json.loads(call(port + 1, method, path, json.dumps(body).encode() if body else None)[1])

    def stored(login):
        return next((x for x in json.loads((run / 'accounts.json').read_text())['accounts'] if (x.get('pw') or {}).get('login') == login), {})

    sign = {'RECOMP_LAUNCHER_PAGE': 'password', 'RECOMP_TEST_PW_FILL': pw.USER + '|' + pw.PASSWORD, 'RECOMP_TEST_PW_SUBMIT': '1'}
    try:
        pw.service(a.accounts, run, port, True)
        proxy(front, port)
        for name in (pw.USER, 'Banned_One'):
            call(port, 'POST', '/auth/password/create', json.dumps({'username': name, 'password': pw.PASSWORD}).encode())
        step('signin', sign, lambda t: ('sign-in without Discord (sign-in): HTTP 200' in t, 'signed in'))
        path, sent = SENT[0]
        hw = sent.get('hw') or {}
        hashes = all(len(v) == 32 and all(c in '0123456789abcdef' for c in v) for v in hw.values())
        pw.time.sleep(6)            # the service saves a moment after a change
        kept = (stored(pw.USER).get('hw') or [{}])[0].get('v') or {}
        good = path == '/auth/password/signin' and hw and hashes and set(kept) == set(hw) and not set(kept.values()) & set(hw.values())
        ok = ok and bool(good)
        print(json.dumps({'step': 'values', 'ok': bool(good), 'sent': len(hw), 'kept': len(kept), 'vm': sent.get('vm', ''),
                          'note': 'fewer than two values: the match below cannot work' if len(hw) < 2 else ''}))
        # the banned player had this hardware with another Windows
        body = {'username': 'Banned_One', 'password': pw.PASSWORD, 'pc': 'ab' * 16, 'hw': hw}
        call(port, 'POST', '/auth/password/signin', json.dumps(body).encode())
        internal('POST', '/internal/account/ban', {'login': 'Banned_One', 'on': True, 'by': 'test', 'reason': '', 'pcs': True})
        switch.write_text('')
        step('saved-on', {}, lambda t: ('saved session checked: HTTP 403' in t, 'refused'))
        step('signin-on', sign, lambda t: ('sign-in without Discord (sign-in): HTTP 403' in t, 'refused'))
        switch.unlink()
        # signed in again while the block is off, then the saved sign-in is checked
        step('signin-off', sign, lambda t: ('sign-in without Discord (sign-in): HTTP 200' in t, 'signed in'))
        step('saved-off', {}, lambda t: ('saved session checked: HTTP 200' in t, 'let in'))
        FAKE['vm'] = 'VirtualBox'
        (run / 'vm-block-enabled').write_text('')
        step('saved-vm', {}, lambda t: ('saved session checked: HTTP 403' in t, 'refused'))
        leads = [(l['kind'], len(l.get('values') or [])) for l in internal('GET', '/internal/leads')]
        devices = [p for p, _ in SENT if p == '/api/me/device']
        good = ('banned-hardware', len(hw)) in leads and ('hardware-match', len(hw)) in leads and devices
        ok = ok and bool(good)
        print(json.dumps({'step': 'leads', 'ok': bool(good), 'leads': leads, 'device_posts': len(devices)}))
    finally:
        for p in pw.OWN:
            if p.poll() is None:
                p.kill()
    print(json.dumps({'ok': ok, 'run': str(run)}))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
