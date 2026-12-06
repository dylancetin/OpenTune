#!/usr/bin/env python3
"""Headless smoke test of OpenTune Standalone over the local control API (OTCP v1).
Generates a sung-like WAV, imports it with note generation, waits for the job,
then reads analysis details, notes and a pitch-curve page. Prints a JSON summary."""
import glob, json, math, os, socket, struct, sys, time, wave

data_dir, wav_path = sys.argv[1], sys.argv[2]

def make_wav(path, sr=44100, secs=4.0):
    # Three held "notes" (A3, C4, E4) with vibrato and harmonics, short gaps.
    notes = [(220.0, 0.2, 1.3), (261.63, 1.5, 2.6), (329.63, 2.8, 3.8)]
    frames = bytearray()
    for i in range(int(sr * secs)):
        t = i / sr; v = 0.0
        for f, a, b in notes:
            if a <= t < b:
                env = min(1.0, (t - a) / 0.03, (b - t) / 0.03)
                ph = 2 * math.pi * f * t + 0.6 * math.sin(2 * math.pi * 5.5 * t)
                v += env * (0.5 * math.sin(ph) + 0.25 * math.sin(2 * ph) + 0.12 * math.sin(3 * ph))
        frames += struct.pack('<h', int(max(-1, min(1, v * 0.6)) * 32767))
    with wave.open(path, 'wb') as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(sr); w.writeframes(bytes(frames))

class Client:
    def __init__(self, rec):
        self.s = socket.create_connection(('127.0.0.1', rec['port']), timeout=30)
        self.buf = b''; self.n = 0
        self.hello = self.call('session.hello', {'token': rec['token'], 'protocol': '1.0',
                                                 'client': {'name': 'linux-smoke', 'version': '0.1'}})
    def call(self, method, params):
        self.n += 1; rid = f'otcp-{self.n}'
        self.s.sendall((json.dumps({'jsonrpc': '2.0', 'id': rid, 'method': method, 'params': params}) + '\n').encode())
        while b'\n' not in self.buf:
            chunk = self.s.recv(1 << 20)
            if not chunk: raise SystemExit('connection closed')
            self.buf += chunk
        line, self.buf = self.buf.split(b'\n', 1)
        msg = json.loads(line)
        if 'error' in msg: raise RuntimeError(f'{method}: {msg["error"]}')
        return msg['result']

make_wav(wav_path)
deadline = time.time() + 60
rec = None
while time.time() < deadline and rec is None:
    for f in glob.glob(os.path.join(data_dir, 'control', 'instances', '*.json')):
        try: rec = json.load(open(f))
        except Exception: pass
    time.sleep(0.5)
if rec is None: raise SystemExit('no discovery file')
c = Client(rec)
out = {'capabilities': c.hello.get('capabilities')}
out['ui'] = c.call('ui.getState', {})
for target in ('onboarding', 'dialogs'):
    try: out['dismiss_' + target] = c.call('ui.dismiss', {'target': target})
    except Exception as e: out['dismiss_' + target] = str(e)
out['uiAfterDismiss'] = c.call('ui.getState', {})
job = c.call('import.start', {'items': [{'path': wav_path}], 'layout': 'single', 'generateNotes': True})
jid = job.get('jobId') or job.get('job', {}).get('jobId')
t0 = time.time()
while True:
    snap = c.call('job.get', {'jobId': jid})
    state = snap.get('state') or snap.get('job', {}).get('state')
    if state in ('succeeded', 'failed', 'cancelled') or time.time() - t0 > 180: break
    time.sleep(0.5)
out['importJob'] = snap; out['importSeconds'] = round(time.time() - t0, 1)
proj = c.call('project.get', {})
out['project'] = proj
# Find a placement/content id anywhere in the import result.
def find(o, key):
    if isinstance(o, dict):
        if key in o: return o[key]
        for v in o.values():
            r = find(v, key)
            if r is not None: return r
    if isinstance(o, list):
        for v in o:
            r = find(v, key)
            if r is not None: return r
pid = find(snap, 'placementId') or find(proj, 'placementId')
cid = find(snap, 'contentId') or find(proj, 'contentId')
if pid:
    t1 = time.time()
    while time.time() - t1 < 240:
        det = c.call('content.getDetails', {'placementId': pid})
        out['details'] = det
        if det.get('analysis', {}).get('f0State') in ('ready', 'failed', 'notRequested'): break
        time.sleep(1)
    out['analysisSeconds'] = round(time.time() - t1, 1)
    t1 = time.time()
    while time.time() - t1 < 120:
        out['notes'] = c.call('content.getNotes', {'placementId': pid, 'limit': 50})
        if out['notes'].get('totalCount'): break
        time.sleep(1)
    t1 = time.time()
    while time.time() - t1 < 240:
        det = c.call('content.getDetails', {'placementId': pid})
        out['detailsAfterRender'] = det
        if det.get('render', {}).get('current') is True: break
        time.sleep(1)
    out['renderSeconds'] = round(time.time() - t1, 1)
if cid and pid:
    # Exercise the vocoder: shift the whole clip +2 semitones and wait for the re-render.
    out['pitchShift'] = c.call('content.setPitchShift', {'contentId': cid, 'pitchShift': {'semitones': 2, 'cents': 0}})
    t1 = time.time(); time.sleep(1)
    while time.time() - t1 < 240:
        det = c.call('content.getDetails', {'placementId': pid})
        out['detailsAfterShift'] = det
        if det.get('render', {}).get('current') is True: break
        time.sleep(1)
    out['shiftRenderSeconds'] = round(time.time() - t1, 1)
    out['exportJob'] = c.call('export.start', {'kind': 'clip', 'target': {'placementId': pid},
                                               'path': wav_path.replace('.wav', '-shifted.wav'), 'ifExists': 'overwrite'})
    ejid = out['exportJob'].get('job', {}).get('jobId') or out['exportJob'].get('jobId')
    t1 = time.time()
    while ejid and time.time() - t1 < 120:
        snap = c.call('job.get', {'jobId': ejid}); out['exportJob'] = snap
        if snap.get('job', {}).get('state') in ('succeeded', 'failed', 'cancelled'): break
        time.sleep(0.5)
if cid:
    out['pitch'] = c.call('content.getPitchCurve', {'contentId': cid, 'range': {'startContentSec': 0.4, 'endContentSec': 0.6}, 'limit': 20})
try: out['log'] = c.call('app.getLog', {})
except Exception as e: out['log'] = str(e)
print(json.dumps(out, indent=1, ensure_ascii=False))
