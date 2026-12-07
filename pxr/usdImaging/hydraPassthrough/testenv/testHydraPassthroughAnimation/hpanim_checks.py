#
# FROZEN. Part of the animation test harness; see HARNESS.md.
#
# The checks (I0-I10), which ones each stage requires, and the runner.

import gc
import glob
import math
import os
import sys
import tempfile
import time as _time
import traceback

from pxr import Usd

import hpanim_adapter as adapter
import hpanim_oracle as oracle
from hpanim_snapshot import (
    close, describe_diff, drawn_instances, evaluate, ideal_mode,
    json_objects, plain, snapshot)

# Checks each stage gate requires. Later stages include earlier ones.
REQUIRED = {
    0: {'H0', 'I0', 'I2', 'I7'},
    1: {'H0', 'I0', 'I1', 'I2', 'I3a', 'I7', 'I9'},
    2: {'H0', 'I0', 'I1', 'I2', 'I3a', 'I3b', 'I4', 'I5', 'I6', 'I7', 'I8',
        'I9'},
}
REPORT_ONLY = {'I8report', 'I10'}

FAILING = ('FAIL', 'ERROR', 'NOTIMPL')
MAX_MESSAGES = 6

# External (production-size) assets: the every-frame requests cover at
# most this many frames from the start; a stride-4 request still covers
# the whole range. Bounds harness memory and time (each cached frame of
# HumanFemale is ~250 MiB of plain Python values).
EXTERNAL_WINDOW = 30


# ---------------------------------------------------------------------------
# assets

class Asset:
    def __init__(self, path, external=False):
        self.path = path
        self.name = os.path.splitext(os.path.basename(path))[0]
        self.external = external
        stage = Usd.Stage.Open(path)
        layer = stage.GetRootLayer()
        info = dict(layer.customLayerData.get('animTest', {}))
        self.info = info
        if external:
            s, e = stage.GetStartTimeCode(), stage.GetEndTimeCode()
            w = min(e, s + EXTERNAL_WINDOW - 1)
            mid = math.floor((s + w) / 2.0)
            self.requests = [(s, w, 1.0), (s, e, 4.0),
                             (s, mid, 1.0), (mid + 1, w, 1.0)]
        else:
            self.requests = [tuple(float(c) for c in r)
                             for r in info['requests']]
        rs = info.get('renderSettings', {})
        self.refine = int(rs.get('refineLevel', 0))
        self.limitations = set(info.get('limitationChecks', []))
        self.expect_tracks = list(info.get('expectTracks', []))
        self.expect_no_tracks = list(info.get('expectNoTracks', []))

    def stage(self):
        return Usd.Stage.Open(self.path)


def request_times(req):
    start, end, stride = req
    n = int(math.floor((end - start) / stride + 1e-9)) + 1
    return [round(start + k * stride, 9) for k in range(n)]


def split_entry(entry):
    path, prop = entry.split('.', 1)
    return path, prop


def find_assets(harness_dir):
    assets = [Asset(p) for p in sorted(
        glob.glob(os.path.join(harness_dir, 'assets', '*.usda')))]
    external = []
    skel = os.environ.get('HDPT_ANIM_PIXAR_SKEL_DIR')
    if skel:
        for f in ('HumanFemale/HumanFemale.walk.usd',
                  'HumanFemale/HumanFemale.keepAlive.usd'):
            external.append(os.path.join(skel, f))
    extra = os.environ.get('HDPT_ANIM_EXTRA_ASSETS')
    if extra:
        external += [p for p in extra.split(':') if p]
    for p in external:
        if not os.path.exists(p):
            raise RuntimeError('external asset not found: %s' % p)
        assets.append(Asset(p, external=True))
    return assets, bool(skel)


# ---------------------------------------------------------------------------
# results

class Result:
    def __init__(self, check, asset, status, messages=(), detail='',
                 tag=None):
        self.check = check
        self.asset = asset
        self.status = status
        self.messages = list(messages)
        self.detail = detail
        self.tag = tag


class Results:
    def __init__(self, stage_num, assets_by_name):
        self.stage_num = stage_num
        self.items = []
        self.assets = assets_by_name

    def add(self, check, asset, ok, messages=(), detail='', tag=None):
        status = 'PASS' if ok else 'FAIL'
        a = self.assets.get(asset)
        if tag and a and tag in a.limitations:
            status = 'XPASS' if ok else 'XFAIL'
        self.items.append(Result(check, asset, status, messages, detail, tag))

    def raw(self, check, asset, status, messages=(), detail=''):
        self.items.append(Result(check, asset, status, messages, detail))


# ---------------------------------------------------------------------------
# rendering with caches

class _StderrCapture:
    """Capture fd 2 (Tf warnings are written there by C++)."""

    def __enter__(self):
        sys.stderr.flush()
        self._tmp = tempfile.TemporaryFile(mode='w+b')
        self._saved = os.dup(2)
        os.dup2(self._tmp.fileno(), 2)
        return self

    def __exit__(self, *exc):
        sys.stderr.flush()
        os.dup2(self._saved, 2)
        os.close(self._saved)
        self._tmp.seek(0)
        self.text = self._tmp.read().decode('utf-8', 'replace')
        self._tmp.close()
        return False


class MappedTrack:
    def __init__(self, oid, prop, frames, values, interpolation, hydra_id):
        self.oid = oid
        self.prop = prop
        self.frames = [float(f) for f in frames]
        self.values = values
        self.interpolation = interpolation
        self.hydra_id = hydra_id


class Renderer:
    def __init__(self, mode):
        self.mode = mode
        self._frames = {}
        self._bases = {}
        self._anims = {}
        self.timings = {}

    def base(self, asset, mode=None):
        key = (asset.path, mode or self.mode)
        if key not in self._bases:
            t0 = _time.time()
            rd = adapter.render_base(asset.stage(), asset.refine, key[1])
            self.timings[(asset.name, 'base')] = _time.time() - t0
            self._bases[key] = (rd, snapshot(rd))
        return self._bases[key][1]

    def base_rd(self, asset, mode=None):
        self.base(asset, mode)
        return self._bases[(asset.path, mode or self.mode)][0]

    def frame(self, asset, t, mode=None):
        key = (asset.path, round(t, 9), mode or self.mode)
        if key not in self._frames:
            t0 = _time.time()
            rd = adapter.render_frame(asset.stage(), t, asset.refine, key[2])
            self.timings.setdefault((asset.name, 'frames'), 0.0)
            self.timings[(asset.name, 'frames')] += _time.time() - t0
            self._frames[key] = snapshot(rd)
        return self._frames[key]

    def drop(self, asset):
        """Free everything cached for an asset (timings are kept)."""
        for cache in (self._frames, self._bases, self._anims):
            for key in [k for k in cache if k[0] == asset.path]:
                del cache[key]

    def anim(self, asset, req, mode=None):
        """(base Snapshot, [MappedTrack], stderr text, base rd)."""
        key = (asset.path, req, mode or self.mode)
        if key not in self._anims:
            t0 = _time.time()
            with _StderrCapture() as cap:
                rd, tracks = adapter.render_animation(
                    asset.stage(), req[0], req[1], req[2], asset.refine,
                    key[2])
            self.timings[(asset.name, 'anim', req)] = _time.time() - t0
            base = snapshot(rd)
            mapped = []
            for tr in tracks:
                oid = base.mapper.object_id(tr.hydraId)
                if tr.interpolation not in ('step', 'linear'):
                    raise ValueError('bad interpolation %r on %s.%s' % (
                        tr.interpolation, oid, tr.property))
                if len(tr.frames) != len(tr.values) or not tr.frames:
                    raise ValueError('frames/values mismatch on %s.%s' % (
                        oid, tr.property))
                if list(tr.frames) != sorted(tr.frames):
                    raise ValueError('unsorted frames on %s.%s' % (
                        oid, tr.property))
                mapped.append(MappedTrack(
                    oid, tr.property, tr.frames,
                    [plain(v) for v in tr.values], tr.interpolation,
                    str(tr.hydraId)))
            keys = [(m.oid, m.prop) for m in mapped]
            if len(keys) != len(set(keys)):
                raise ValueError('duplicate tracks in response')
            self._anims[key] = (base, mapped, cap.text, rd)
        return self._anims[key]


def apply_tracks(base, tracks, t):
    snap = base.copy()
    for tr in tracks:
        if tr.oid not in snap.objects:
            raise KeyError('track for unknown object %s' % tr.oid)
        snap.objects[tr.oid][tr.prop] = evaluate(
            tr.frames, tr.values, tr.interpolation, t)
    return snap


# ---------------------------------------------------------------------------
# comparisons

def _match_multiset(exp, got, **tol):
    if len(exp) != len(got):
        return False
    remaining = list(got)
    for e in exp:
        for i, g in enumerate(remaining):
            if close(e, g, **tol):
                del remaining[i]
                break
        else:
            return False
    return True


def _match_set(exp, got, **tol):
    """Every expected element has a close got element and vice versa."""
    return all(any(close(e, g, **tol) for g in got) for e in exp) and \
        all(any(close(e, g, **tol) for e in exp) for g in got)


def compare_snapshots(exp, got, base=None):
    """Messages for every difference; objects whose topology differs from
    the base are skipped and returned separately (I9's domain)."""
    msgs, skipped = [], set()
    for oid, props in exp.objects.items():
        if oid not in got.objects:
            msgs.append('%s missing' % oid)
            continue
        ref = base or got
        if exp.kinds[oid] == 'mesh' and oid in ref.meta and \
                exp.meta[oid]['topology'] != ref.meta[oid]['topology']:
            skipped.add(oid)
            continue
        gprops = got.objects[oid]
        instanced = exp.meta[oid].get('instanced')
        if instanced:
            ek, em = drawn_instances(exp, oid)
            gk, gm = drawn_instances(got, oid)
            if ek is not None and gk is not None:
                if set(ek) != set(gk):
                    msgs.append('%s drawn instances %s vs %s' % (
                        oid, sorted(ek), sorted(gk)))
                else:
                    bad = [k for k in ek if not close(ek[k], gk[k])]
                    if bad:
                        msgs.append('%s drawn instances differ at %s' % (
                            oid, bad[:3]))
            else:
                e = em if em is not None else list(ek.values())
                g = gm if gm is not None else list(gk.values())
                if not _match_multiset(e, g):
                    msgs.append('%s drawn instance multiset differs' % oid)
        for prop, ev in props.items():
            if instanced and prop in ('transform', 'instanceTransforms',
                                      'instanceIndices'):
                continue
            if prop not in gprops:
                msgs.append('%s.%s missing' % (oid, prop))
            elif not close(ev, gprops[prop]):
                msgs.append('%s.%s: %s' % (
                    oid, prop, describe_diff(ev, gprops[prop])))
    for oid in got.objects:
        if oid not in exp.objects:
            msgs.append('%s unexpected' % oid)
    return msgs, skipped


def oracle_messages(stage, snap, t, refine):
    """I2: compare a snapshot at time t with the USD API oracle."""
    msgs = []
    for oid, props in snap.objects.items():
        kind = snap.kinds[oid]
        if kind == 'mesh':
            msgs += _oracle_mesh(stage, snap, oid, props, t, refine)
        elif kind == 'camera':
            exp = oracle.camera(stage, oid, t)
            msgs += _compare_dict(oid, exp, props)
        elif kind == 'light':
            exp = oracle.light(stage, oid, t)
            msgs += _compare_dict(oid, exp, props)
        elif kind == 'material':
            exp = oracle.material_params(stage, oid, t)
            msgs += _compare_dict(oid, exp, props)
    return msgs


def _compare_dict(oid, exp, props):
    msgs = []
    for k, v in (exp or {}).items():
        if v is None or k not in props:
            continue
        if not close(v, props[k]):
            msgs.append('%s.%s oracle: %s' % (
                oid, k, describe_diff(v, props[k])))
    return msgs


def _oracle_mesh(stage, snap, oid, props, t, refine):
    msgs = []
    if snap.meta[oid].get('instanced'):
        keyed, multi = drawn_instances(snap, oid)
        if keyed is not None and keyed and \
                next(iter(keyed))[0] == 'ni':
            for k, world in keyed.items():
                exp = oracle.proxy_world(stage, k[1], t)
                if exp is None:
                    msgs.append('%s: no prim at %s' % (oid, k[1]))
                elif not close(exp, world):
                    msgs.append('%s instance %s oracle: %s' % (
                        oid, k[1], describe_diff(exp, world)))
        else:
            exp = oracle.point_instance_worlds(stage, oid, t)
            if exp is None:
                msgs.append('%s: not under a point instancer prototype' % oid)
            elif keyed is not None:
                if set(exp) != set(keyed):
                    msgs.append('%s drawn instances %s, oracle %s' % (
                        oid, sorted(keyed), sorted(exp)))
                else:
                    bad = [k for k in exp if not close(exp[k], keyed[k])]
                    if bad:
                        msgs.append('%s instances %s differ from oracle' % (
                            oid, bad[:3]))
            elif not _match_multiset(list(exp.values()), multi):
                msgs.append('%s drawn instance multiset differs from '
                            'oracle (%d vs %d)' % (oid, len(exp), len(multi)))
    else:
        exp = oracle.mesh_transform(stage, oid, t)
        if exp is not None and not close(exp, props['transform']):
            msgs.append('%s.transform oracle: %s' % (
                oid, describe_diff(exp, props['transform'])))
    vis = oracle.visibility(stage, oid, t)
    if vis is not None and vis != props['visibility']:
        msgs.append('%s.visibility oracle %s, got %s' % (
            oid, vis, props['visibility']))
    dc = oracle.display_color(stage, oid, t)
    got = props.get('primvars:displayColor')
    if dc is not None and got is not None:
        interp, value = dc
        if not isinstance(got, list):
            got = [got]
        if not _match_set(value, got, rtol=1e-4, atol=1e-5):
            msgs.append('%s displayColor (%s) oracle: %s' % (
                oid, interp, describe_diff(value, got)))
    if refine == 0:
        pts = oracle.points(stage, oid, t)
        if pts is not None and not _match_set(
                pts, props['points'], rtol=1e-4, atol=1e-5):
            msgs.append('%s.points oracle: %d distinct expected vs %d got' % (
                oid, len(pts), len(props['points'])))
    return msgs


# ---------------------------------------------------------------------------
# the checks

class Harness:
    def __init__(self, stage_num, harness_dir, only=None):
        self.stage_num = stage_num
        self.dir = harness_dir
        self.assets, self.have_pixar = find_assets(harness_dir)
        if only:
            self.assets = [a for a in self.assets if a.name in only]
        self.results = Results(stage_num, {a.name: a for a in self.assets})
        self.mode = 'deindexed' if stage_num == 1 else 'welded'
        self.r = Renderer(self.mode)
        self.required = REQUIRED[stage_num]

    # -- helpers ------------------------------------------------------------

    def _run(self, check, asset_name, fn):
        try:
            fn()
        except NotImplementedError as e:
            self.results.raw(check, asset_name, 'NOTIMPL', [str(e)])
        except Exception:
            self.results.raw(check, asset_name, 'ERROR',
                             [traceback.format_exc(limit=6)])

    def internal(self):
        return [a for a in self.assets if not a.external]

    # -- I0 -----------------------------------------------------------------

    def check_I0(self):
        for name in ('xform_hierarchy', 'native_instancing', 'skel_simple',
                     'vertex_anim'):
            asset = self.results.assets.get(name)
            if not asset:
                continue

            def counts(asset=asset):
                c = adapter.debug_counts(asset.stage(), 50, asset.refine)
                ok = len(c) == 50 and all(x == c[0] for x in c[1:]) and \
                    'tasks' in c[0] and 'drawItems' in c[0]
                self.results.add('I0', asset.name, ok,
                                 [] if ok else ['counts: first %r, last %r' % (
                                     c[0] if c else None,
                                     c[-1] if c else None)],
                                 'repeated renders')
            self._run('I0', asset.name, counts)

            def survives(asset=asset):
                stage = asset.stage()
                adapter.render_base(stage, asset.refine, self.mode)
                try:
                    ok = stage.GetPseudoRoot().IsValid() and \
                        stage.GetPrimAtPath('/World').IsValid()
                    msgs = []
                except Exception as e:
                    ok, msgs = False, ['stage expired: %s' % e]
                self.results.add('I0', asset.name, ok, msgs,
                                 'stage valid after render')
            self._run('I0', asset.name, survives)

    # -- I1 / I2 / I3 / I9 ----------------------------------------------------

    def check_tracks(self):
        """I1, I2 (on tracks), I3a, I3b, I9, I5 in one pass per request."""
        for asset in self.assets:
            def run(asset=asset):
                topo_skipped = set()
                warnings = ''
                stage = None if asset.external else asset.stage()
                for ri, req in enumerate(asset.requests):
                    base, tracks, err, _ = self.r.anim(asset, req)
                    warnings += err
                    keys = {(tr.oid, tr.prop) for tr in tracks}
                    i1, i2 = [], []
                    for t in request_times(req):
                        exp = self.r.frame(asset, t)
                        got = apply_tracks(base, tracks, t)
                        m, sk = compare_snapshots(exp, got, base)
                        topo_skipped |= sk
                        i1 += ['t=%g %s' % (t, x) for x in m]
                        if stage is not None:
                            # Topology-changed meshes hold their base
                            # topology by design (I9's domain), so like I1,
                            # I2 can't compare them with USD at t.
                            held = got.copy()
                            for oid in sk:
                                held.objects.pop(oid, None)
                            i2 += ['t=%g %s' % (t, x) for x in
                                   oracle_messages(stage, held, t,
                                                   asset.refine)]
                    d = 'request %s' % (req,)
                    self.results.add('I1', asset.name, not i1, i1, d)
                    if stage is not None:
                        self.results.add('I2', asset.name, not i2, i2,
                                         d + ' (tracks)')
                    if not asset.external:
                        self._I3(asset, ri, req, keys)
                    self._I5(asset, req, base, tracks)
                if topo_skipped:
                    missing = [o for o in sorted(topo_skipped)
                               if not _warned(warnings, o)]
                    self.results.add(
                        'I9', asset.name, not missing,
                        ['topology changed without a warning naming %s' % o
                         for o in missing], 'topology warnings')
                    multi = [o for o in sorted(topo_skipped)
                             if _warn_count(warnings, o) > len(asset.requests)]
                    if multi:
                        self.results.add('I9', asset.name, False,
                                         ['warned more than once per render '
                                          'for %s' % o for o in multi],
                                         'warning count')
                elif asset.name == 'topology_change':
                    self.results.add('I9', asset.name, False,
                                     ['topology change was not detected'],
                                     'topology warnings')
            self._run('I1', asset.name, run)

    def _I3(self, asset, ri, req, keys):
        if asset.name == 'static':
            self.results.add('I3a', asset.name, not keys,
                             ['unexpected tracks: %s' % sorted(keys)[:5]]
                             if keys else [], 'request %s' % (req,))
        if ri == 0:
            missing = [e for e in asset.expect_tracks
                       if split_entry(e) not in keys]
            self.results.add('I3a', asset.name, not missing,
                             ['missing track %s' % e for e in missing],
                             'expectTracks')
        present = [e for e in asset.expect_no_tracks
                   if split_entry(e) in keys]
        self.results.add('I3b', asset.name, not present,
                         ['unexpected track %s' % e for e in present],
                         'expectNoTracks, request %s' % (req,))

    def _I5(self, asset, req, base, tracks):
        msgs = []
        for tr in tracks:
            if tr.oid not in base.objects:
                continue
            b = base.objects[tr.oid].get(tr.prop)
            # Every value within tolerance of the base itself (not of the
            # first value): dropping the track then loses at most one
            # tolerance, which the other checks accept.
            if b is not None and all(close(v, b) for v in tr.values):
                msgs.append('%s.%s is constant and equal to the base; '
                            'it should have been dropped' % (tr.oid, tr.prop))
        self.results.add('I5', asset.name, not msgs, msgs,
                         'request %s' % (req,))

    # -- I2 on full renders ---------------------------------------------------

    def check_I2_frames(self):
        for asset in self.internal():
            def run(asset=asset):
                stage = asset.stage()
                msgs = []
                times = sorted({t for req in asset.requests
                                for t in request_times(req)})
                for t in times:
                    snap = self.r.frame(asset, t)
                    msgs += ['t=%g %s' % (t, m) for m in
                             oracle_messages(stage, snap, t, asset.refine)]
                self.results.add('I2', asset.name, not msgs, msgs,
                                 'full renders, %d times' % len(times))
            self._run('I2', asset.name, run)

    # -- I4 -----------------------------------------------------------------

    def check_I4(self):
        for asset in self.assets:
            def run(asset=asset):
                reqs = asset.requests
                msgs = []
                for req in reqs:
                    _, tracks, _, _ = self.r.anim(asset, req)
                    for tr in tracks:
                        if len(tr.frames) > 1 and not (
                                abs(tr.frames[0] - req[0]) < 1e-9 and
                                abs(tr.frames[-1] - req[1]) < 1e-9):
                            msgs.append('%s.%s frames %g..%g, request %s' % (
                                tr.oid, tr.prop, tr.frames[0],
                                tr.frames[-1], req))
                for a in reqs:
                    for b in reqs:
                        if a is b or a[2] != b[2] or \
                                abs(a[1] + a[2] - b[0]) > 1e-9:
                            continue
                        whole = (a[0], b[1], a[2])
                        if whole not in reqs:
                            continue
                        msgs += self._I4_tiling(asset, a, b, whole)
                self.results.add('I4', asset.name, not msgs, msgs,
                                 'endpoints and range tiling')
            self._run('I4', asset.name, run)

    def _I4_tiling(self, asset, a, b, whole):
        base_a, ta, _, _ = self.r.anim(asset, a)
        base_b, tb, _, _ = self.r.anim(asset, b)
        base_w, tw, _, _ = self.r.anim(asset, whole)
        merged = {}
        for tr in ta + tb:
            m = merged.setdefault((tr.oid, tr.prop), {})
            for f, v in zip(tr.frames, tr.values):
                m[f] = (v, tr.interpolation)
        # A property with no track in one half holds its base value there
        # (dedupe dropped it), as a client applying each range to the base
        # would see it.
        for half, half_tracks, half_base in ((a, ta, base_a),
                                             (b, tb, base_b)):
            present = {(tr.oid, tr.prop) for tr in half_tracks}
            for key, m in merged.items():
                if key in present:
                    continue
                v = half_base.objects.get(key[0], {}).get(key[1])
                if v is None:
                    continue
                interp = next(iter(m.values()))[1]
                for f in request_times(half):
                    m[f] = (v, interp)
        union = []
        for (oid, prop), samples in merged.items():
            frames = sorted(samples)
            union.append(MappedTrack(
                oid, prop, frames, [samples[f][0] for f in frames],
                samples[frames[0]][1], ''))
        msgs = []
        times = request_times(whole)
        times += [t + whole[2] / 2.0 for t in times[:-1]]
        for t in sorted(times):
            u = apply_tracks(base_a, union, t)
            w = apply_tracks(base_w, tw, t)
            m, _ = compare_snapshots(w, u)
            msgs += ['%s+%s vs %s at t=%g: %s' % (a, b, whole, t, x)
                     for x in m]
        return msgs

    # -- I6 -----------------------------------------------------------------

    def check_I6(self):
        for asset in self.assets:
            def run(asset=asset):
                msgs = []
                rd1 = adapter.render_base(asset.stage(), asset.refine,
                                          'welded')
                rd2 = adapter.render_base(asset.stage(), asset.refine,
                                          'welded')
                s1, s2 = snapshot(rd1), snapshot(rd2)
                m, _ = compare_snapshots(s1, s2)
                msgs += ['repeat base: %s' % x for x in m]
                h1, h2 = adapter.mapping_hashes(rd1), adapter.mapping_hashes(rd2)
                if h1 != h2:
                    msgs.append('mapping hashes differ between base renders')
                for req in asset.requests:
                    _, _, _, rd = self.r.anim(asset, req, 'welded')
                    if adapter.mapping_hashes(rd) != h1:
                        msgs.append('mapping hashes differ for request %s' %
                                    (req,))
                _, tracks, _, _ = self.r.anim(asset, asset.requests[0],
                                              'welded')
                vertex = {tr.oid for tr in tracks
                          if tr.prop in ('points', 'normals')}
                welded = snapshot(rd1)
                deind = snapshot(adapter.render_base(
                    asset.stage(), asset.refine, 'deindexed'))
                for oid in sorted(vertex):
                    nw = len(welded.objects[oid]['points'])
                    nd = len(deind.objects[oid]['points'])
                    if nw != nd:
                        msgs.append('%s has vertex tracks but is welded '
                                    '(%d vs %d deindexed points)' % (
                                        oid, nw, nd))
                self.results.add('I6', asset.name, not msgs, msgs,
                                 'determinism and weld exclusion')
            self._run('I6', asset.name, run)

    # -- I7 -----------------------------------------------------------------

    def check_I7(self):
        for asset in self.assets:
            def canonical(asset=asset):
                stage = asset.stage()
                ct = oracle.canonical_time(stage)
                t = ct.GetValue() if not ct.IsEarliestTime() else None
                base = self.r.base(asset, 'welded')
                if t is None:
                    # EarliestTime has no frame number; compare with the
                    # earliest authored time instead (same held values).
                    t = _earliest_authored(stage)
                if t is None:
                    self.results.add('I7', asset.name, True, [],
                                     'canonical time (no animation)')
                    return
                exp = self.r.frame(asset, t, 'welded')
                m, _ = compare_snapshots(exp, base)
                self.results.add('I7', asset.name, not m, m,
                                 'base == render_frame(%g)' % t)
            self._run('I7', asset.name, canonical)

            if asset.external:
                continue

            def baseline(asset=asset):
                import json
                path = os.path.join(self.dir, 'baseline', asset.name + '.json')
                stage = asset.stage()
                if not oracle.canonical_matches_earliest(stage):
                    self.results.add('I7', asset.name, True, [],
                                     'baseline n/a (canonical time differs '
                                     'from EarliestTime)')
                    return
                with open(path) as f:
                    want = json_objects(json.load(f))
                base = self.r.base(asset, 'welded')
                msgs = []
                for oid, props in want.items():
                    if oid not in base.objects:
                        msgs.append('%s missing' % oid)
                        continue
                    vertex = oracle.is_vertex_animated(stage, oid)
                    for prop, v in props.items():
                        if vertex and (prop in ('points', 'normals') or
                                       prop.startswith('primvars:')):
                            continue
                        g = base.objects[oid].get(prop)
                        if not close(v, g):
                            msgs.append('%s.%s: %s' % (
                                oid, prop, describe_diff(v, g)))
                for oid in base.objects:
                    if oid not in want:
                        msgs.append('%s not in baseline' % oid)
                self.results.add('I7', asset.name, not msgs, msgs,
                                 'baseline')
            self._run('I7', asset.name, baseline)

    # -- I8 -----------------------------------------------------------------

    def check_I8(self):
        for asset in self.internal():
            def run(asset=asset):
                for req in asset.requests:
                    samples = request_times(req)
                    if len(samples) < 2:
                        continue
                    _, tracks, _, _ = self.r.anim(asset, req)
                    mids = set()
                    for a, b in zip(samples, samples[1:]):
                        mids |= {a + q * (b - a) for q in (0.25, 0.5, 0.75)}
                        mids |= {float(f) for f in range(
                            int(math.floor(a)) + 1, int(math.ceil(b)))}
                    mids = sorted(m for m in mids
                                  if all(abs(m - s) > 1e-9 for s in samples))
                    mode_msgs, err_max, err_at = [], 0.0, None
                    for tr in tracks:
                        exact = [self.r.frame(asset, s).objects.get(
                            tr.oid, {}).get(tr.prop) for s in samples]
                        if any(v is None for v in exact):
                            continue
                        mode = ideal_mode(tr.prop, exact[0])
                        for t in mids:
                            got = evaluate(tr.frames, tr.values,
                                           tr.interpolation, t)
                            ideal = evaluate(samples, exact, mode, t)
                            if not close(ideal, got):
                                mode_msgs.append(
                                    '%s.%s at t=%g (%s track): %s' % (
                                        tr.oid, tr.prop, t,
                                        tr.interpolation,
                                        describe_diff(ideal, got)))
                    d = 'request %s' % (req,)
                    self.results.add('I8', asset.name, not mode_msgs,
                                     mode_msgs, d)
                    # Informational: how much precision the sampled tracks
                    # lose against USD at the in-between times (e.g. spline
                    # curvature, jumps, dual-valued knots). Never gating.
                    worst = {}
                    for tr in tracks:
                        for t in mids:
                            exp = self.r.frame(asset, t).objects.get(
                                tr.oid, {}).get(tr.prop)
                            if exp is None:
                                continue
                            got = evaluate(tr.frames, tr.values,
                                           tr.interpolation, t)
                            err = max_abs_diff(exp, got)
                            if err > worst.get((tr.oid, tr.prop), (0.0,))[0]:
                                worst[(tr.oid, tr.prop)] = (err, t)
                    lines = ['%s.%s max |err| %.4g at t=%g' % (
                        oid, prop, e, t) for (oid, prop), (e, t) in
                        sorted(worst.items(), key=lambda kv: -kv[1][0])
                        if e > 1e-6]
                    self.results.raw('I8report', asset.name, 'INFO',
                                     ['%s: %s' % (d, '; '.join(lines[:3])
                                                  if lines else
                                                  'no loss above 1e-6')])
            self._run('I8', asset.name, run)

    # -- I10 ----------------------------------------------------------------

    def report_I10(self):
        rows = {}
        for key, secs in self.r.timings.items():
            rows.setdefault(key[0], {})[key[1] if len(key) == 2 else
                                        'anim %s' % (key[2],)] = secs
        for name in sorted(rows):
            parts = ', '.join('%s %.2fs' % (k, v)
                              for k, v in sorted(rows[name].items()))
            self.results.raw('I10', name, 'INFO', [parts])

    # -- run ----------------------------------------------------------------

    def check_H0(self):
        import hpanim_selftest as selftest

        def units():
            m = selftest.unit_tests()
            self.results.add('H0', 'harness', not m, m, 'interpolation units')

        def mutations():
            m = selftest.mutation_tests(self.internal())
            self.results.add('H0', 'harness', not m, m, 'mutation tests')
        self._run('H0', 'harness', units)
        self._run('H0', 'harness', mutations)

    def _asset_checks(self):
        self.check_I7()
        self.check_I2_frames()
        if self.stage_num >= 1:
            self.check_tracks()
        if self.stage_num >= 1:
            self.check_I8()  # I8 required at stage 2; I8report always info
        if self.stage_num >= 2:
            self.check_I4()
            self.check_I6()

    def run(self):
        # The caches hold millions of acyclic tuples; with the cyclic GC on,
        # every full collection rescans them all (9x slower on HumanFemale).
        # Collect explicitly after each external asset instead.
        gc.disable()
        try:
            self._run_all()
        finally:
            gc.enable()
        self.report_I10()
        return self.report()

    def _run_all(self):
        self.check_H0()
        self.check_I0()
        # Internal assets together, then each external asset on its own,
        # freeing its cached renders before the next one.
        everything = self.assets
        external = [a for a in everything if a.external]
        self.assets = [a for a in everything if not a.external]
        self._asset_checks()
        for asset in external:
            self.assets = [asset]
            self._asset_checks()
            self.r.drop(asset)
            gc.collect()
        self.assets = everything

    def report(self):
        out = sys.stdout
        items = self.results.items
        out.write('\nAnimation harness, stage %d (mode %s)\n' % (
            self.stage_num, self.mode))
        if not self.have_pixar:
            out.write('SKIPPED (env var not set): HDPT_ANIM_PIXAR_SKEL_DIR '
                      'assets\n')
        checks = sorted({i.check for i in items},
                        key=lambda c: (c[0] != 'H', len(c.rstrip('ab')), c))
        failed = False
        for check in checks:
            mine = [i for i in items if i.check == check]
            counts = {}
            for i in mine:
                counts[i.status] = counts.get(i.status, 0) + 1
            req = check in self.required
            label = 'required' if req else (
                'report' if check in REPORT_ONLY else 'not required yet')
            out.write('\n%-9s %-17s %s\n' % (check, '(%s)' % label, ', '.join(
                '%s %d' % kv for kv in sorted(counts.items()))))
            notimpl = {}
            for i in mine:
                if i.status == 'NOTIMPL':
                    notimpl.setdefault(i.messages[0] if i.messages else '',
                                       []).append(i.asset)
            for msg, names in sorted(notimpl.items()):
                out.write('    NOTIMPL  %d assets: %s\n' % (len(names), msg))
                if req:
                    failed = True
            for i in mine:
                if i.status in ('PASS', 'NOTIMPL'):
                    continue
                if i.status == 'INFO':
                    out.write('    %-34s %s\n' % (i.asset, i.messages[0]))
                    continue
                out.write('    %-8s %-30s %s\n' % (i.status, i.asset,
                                                    i.detail))
                for m in i.messages[:MAX_MESSAGES]:
                    for line in str(m).rstrip().splitlines():
                        out.write('             %s\n' % line)
                if len(i.messages) > MAX_MESSAGES:
                    out.write('             ... %d more\n' % (
                        len(i.messages) - MAX_MESSAGES))
                if req and i.status in FAILING:
                    failed = True
        missing = [c for c in self.required if c not in checks]
        for c in missing:
            out.write('\n%s required but produced no results\n' % c)
            failed = True
        out.write('\nRESULT: %s\n' % ('FAIL' if failed else 'PASS'))
        return 1 if failed else 0


def max_abs_diff(a, b):
    """Largest absolute element difference (inf on shape mismatch)."""
    from pxr import Gf
    if isinstance(a, Gf.Matrix4d) and isinstance(b, Gf.Matrix4d):
        return max(abs(a[r][c] - b[r][c]) for r in range(4) for c in range(4))
    if isinstance(a, (list, tuple)) and isinstance(b, (list, tuple)):
        if len(a) != len(b):
            return float('inf')
        return max([max_abs_diff(x, y) for x, y in zip(a, b)] or [0.0])
    if isinstance(a, bool) or isinstance(b, bool):
        return 0.0 if a == b else 1.0
    try:
        return abs(float(a) - float(b))
    except (TypeError, ValueError):
        return 0.0 if a == b else float('inf')


def _warned(text, oid):
    return _warn_count(text, oid) > 0


def _warn_count(text, oid):
    return sum(1 for line in text.splitlines()
               if oid in line and 'topology' in line.lower())


def _earliest_authored(stage):
    times = []
    for prim in stage.TraverseAll():
        for attr in prim.GetAttributes():
            t = oracle._attr_first_time(attr)
            if t is not None:
                times.append(t)
    for proto in stage.GetPrototypes():
        for prim in Usd.PrimRange(proto):
            for attr in prim.GetAttributes():
                t = oracle._attr_first_time(attr)
                if t is not None:
                    times.append(t)
    return min(times) if times else None
