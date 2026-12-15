#!/pxrpythonsubst
#
# Render managers running at the same time. Worker threads render, extract
# and package animation concurrently, with their own stages and with stages
# shared between threads, and with fresh and reused managers. Every result
# must match a serial render of the same job.
#
# Initialize, Render, RenderAnimation, the Extract* calls
# (ExtractAnimationCopy included) and Cleanup release the GIL, so this runs
# Hydra on several threads at once, interleaved with Python work (the
# fingerprinting below) on the others. A short run is part of ctest; run it
# longer by hand to soak:
#
#   HDPT_STRESS_SECONDS    threaded phase length (default 20; ctest
#                          sets 10)
#   HDPT_STRESS_THREADS    worker threads (default 8, at most the cores)
#   HDPT_STRESS_SEED       random seed (default: from the clock, printed)
#   HDPT_ANIM_PIXAR_SKEL_DIR  adds the HumanFemale walk (slow and large)

import glob
import hashlib
import os
import random
import sys
import threading
import time
import unittest

from pxr import HydraPassthrough, Sdf, Usd

HERE = os.path.dirname(os.path.abspath(__file__))
MAX_FRAMES = 24

# Getters that take arguments, and attributes with no Python converter
# (faceVaryingChannels; GetFaceVaryingChannels covers it). Every other
# attribute and Get* is walked.
_SKIP = {'GetPrimvar', 'GetInstancePrimvar', 'faceVaryingChannels'}


# ---------------------------------------------------------------------------
# fingerprints

def _plain(v, depth=0):
    """A comparable plain-Python form of a render data value: Vt arrays
    become (type, bytes), objects become dicts of their data attributes and
    no-argument getters. Raises on anything it can't represent, so no data
    is skipped silently."""
    if depth > 8:
        raise RuntimeError('value nests too deeply: %r' % (v,))
    if isinstance(v, HydraPassthrough.ValueDescriptor):
        return ('VD', v.GetTypeName(), _plain(v.GetValue(), depth + 1))
    if v is None or isinstance(v, (bool, int, float, str)):
        return v
    if isinstance(v, Sdf.Path):
        return str(v)
    if isinstance(v, (list, tuple)):
        items = [_plain(x, depth + 1) for x in v]
        # Primvars and material params (wrapped with a `name` attribute)
        # come from hash maps; their order carries no meaning.
        if items and all(isinstance(x, dict) and 'name' in x for x in items):
            items.sort(key=lambda x: str(x['name']))
        return items
    if isinstance(v, dict):
        return sorted((str(k), _plain(x, depth + 1)) for k, x in v.items())
    try:
        return (type(v).__name__, memoryview(v).tobytes())
    except TypeError:
        pass
    if type(v).__module__.startswith(('pxr.Gf', 'pxr.Tf')):
        # Gf values without the buffer protocol (ranges), and enums.
        return (type(v).__name__, repr(v))
    if not type(v).__module__.startswith('pxr.HydraPassthrough'):
        raise TypeError('no fingerprint for %s: %r' % (type(v), v))
    # A wrapped data object: walk its attributes and getters.
    out = {}
    for name in dir(v):
        if name.startswith('_') or name in _SKIP:
            continue
        attr = getattr(v, name)
        if callable(attr):
            if not name.startswith('Get'):
                continue
            attr = attr()
        out[name] = _plain(attr, depth + 1)
    if not out:
        raise TypeError('no data found on %s' % type(v))
    return out


_KINDS = (
    ('meshes', 'GetMeshIds', 'GetMesh'),
    ('cameras', 'GetCameraIds', 'GetCamera'),
    ('lights', 'GetLightIds', 'GetLight'),
    ('materials', 'GetMaterialIds', 'GetMaterial'),
    ('instancers', 'GetSceneGraphInstancerIds', 'GetSceneGraphInstancer'),
)


def _digest(obj):
    return hashlib.sha256(repr(obj).encode()).hexdigest()


def fingerprint_render_data(data):
    out = []
    for kind, ids_getter, getter in _KINDS:
        ids = sorted(str(p) for p in getattr(data, ids_getter)())
        out.append((kind, [(i, _plain(getattr(data, getter)(Sdf.Path(i))))
                           for i in ids]))
    return _digest(out)


def fingerprint_animation(anim):
    tracks = []
    for i in range(anim.GetTrackCount()):
        t = anim.GetTrack(i)
        tracks.append((str(t.id), t.property, t.interpolation,
                       list(t.GetFrames()),
                       [_plain(v) for v in t.GetValues()]))
    tracks.sort(key=lambda t: (t[0], t[1]))
    return _digest((list(anim.GetFrames()), tracks,
                    sorted(str(p) for p in anim.GetTopologyChangedIds())))


# ---------------------------------------------------------------------------
# jobs

def find_assets():
    # ctest runs this in a copy of the harness's testenv; by hand, from
    # the source tree, the assets are beside this file.
    assetDir = 'assets'
    if not os.path.isdir(assetDir):
        assetDir = os.path.join(HERE, 'testHydraPassthroughAnimation', 'assets')
    paths = sorted(glob.glob(os.path.join(assetDir, '*.usda')))
    if not paths:
        raise RuntimeError('no assets found in %s' % assetDir)
    skel = os.environ.get('HDPT_ANIM_PIXAR_SKEL_DIR')
    if skel:
        paths.append(os.path.join(
            skel, 'HumanFemale', 'HumanFemale.walk.usd'))
    for p in paths:
        if not os.path.exists(p):
            raise RuntimeError('asset not found: %s' % p)
    return paths


def frame_range(stage):
    start = stage.GetStartTimeCode() \
        if stage.HasAuthoredMetadata('startTimeCode') else 1.0
    end = stage.GetEndTimeCode() \
        if stage.HasAuthoredMetadata('endTimeCode') else start + 9.0
    return start, min(end, start + MAX_FRAMES - 1)


def new_manager():
    m = HydraPassthrough.RenderManager()
    m.Initialize(HydraPassthrough.RenderSettings())
    return m


_EXTRACT = {
    'raw': 'ExtractRenderDataCopy',
    'deindexed': 'ExtractDeindexedRenderDataCopy',
    'welded': 'ExtractWeldedRenderDataCopy',
}


def run_job(manager, stage, kind, mode):
    """Render one job and extract in one mode ('raw', 'deindexed' or
    'welded'); returns its fingerprints. The caller owns the manager and
    its cleanup."""
    if kind == 'base':
        manager.Render(stage)
        data = manager.GetRenderData()
        return (fingerprint_render_data(getattr(data, _EXTRACT[mode])()),)
    start, end = frame_range(stage)
    manager.RenderAnimation(stage, start, end, 1.0)
    data = manager.GetRenderData()
    # Extract both before fingerprinting either, as the server would, so
    # the Python work below overlaps other threads' renders.
    base = getattr(data, _EXTRACT[mode])()
    anim = data.ExtractAnimationCopy(mode)
    return (fingerprint_render_data(base), fingerprint_animation(anim))


def run_cold(stage, kind, mode):
    m = new_manager()
    try:
        return run_job(m, stage, kind, mode)
    finally:
        m.Cleanup()


# ---------------------------------------------------------------------------

class TestConcurrency(unittest.TestCase):

    def test_ConcurrentManagersMatchSerial(self):
        seconds = float(os.environ.get('HDPT_STRESS_SECONDS', '20'))
        threads = int(os.environ.get('HDPT_STRESS_THREADS',
                                     str(min(8, os.cpu_count() or 1))))
        seed = int(os.environ.get('HDPT_STRESS_SEED',
                                  str(int(time.time() * 1000) % 2**31)))
        print('concurrency stress: %gs, %d threads, seed %d '
              '(HDPT_STRESS_SEED to repeat)' % (seconds, threads, seed))
        sys.stdout.flush()

        assets = find_assets()
        # Stages shared by every thread, opened up front.
        shared = {p: Usd.Stage.Open(p) for p in assets}
        jobs = [(p, k, mode) for p in assets for k in ('base', 'anim')
                for mode in sorted(_EXTRACT)]

        # Serial references, twice: a job that differs from itself
        # serially would make the threaded comparison meaningless.
        serialStart = time.time()
        reference = {}
        for job in jobs:
            reference[job] = run_cold(shared[job[0]], *job[1:])
        serialSeconds = time.time() - serialStart
        for job in jobs:
            self.assertEqual(run_cold(shared[job[0]], *job[1:]),
                             reference[job],
                             'serial renders differ: %s %s %s' % job)

        failures = []
        counts = []
        lock = threading.Lock()
        threadedStart = time.time()
        deadline = threadedStart + seconds

        def worker(index):
            rng = random.Random(seed * 1000 + index)
            reused = None
            done = 0
            try:
                while time.time() < deadline:
                    with lock:
                        if len(failures) >= 5:
                            return
                    job = rng.choice(jobs)
                    path, kind, mode = job
                    stageMode = rng.choice(('shared', 'own'))
                    managerMode = rng.choice(('fresh', 'reused'))
                    if stageMode == 'shared':
                        stage = shared[path]
                    else:
                        stage = Usd.Stage.Open(path)
                    if managerMode == 'fresh':
                        got = run_cold(stage, kind, mode)
                    else:
                        if reused is None:
                            reused = new_manager()
                        got = run_job(reused, stage, kind, mode)
                    if got != reference[job]:
                        with lock:
                            failures.append(
                                '%s %s %s (%s stage, %s manager, thread %d)'
                                % (os.path.basename(path), kind, mode,
                                   stageMode, managerMode, index))
                    done += 1
                    # Drop the reused manager now and then, so Cleanup
                    # also runs alongside other threads' renders.
                    if reused is not None and rng.random() < 0.2:
                        reused.Cleanup()
                        reused = None
            except Exception as e:
                with lock:
                    failures.append('thread %d raised %r' % (index, e))
            finally:
                if reused is not None:
                    reused.Cleanup()
                with lock:
                    counts.append(done)

        workers = [threading.Thread(target=worker, args=(i,))
                   for i in range(threads)]
        for w in workers:
            w.start()
        # A deadlock is the likely way for this to break: fail with the
        # seed rather than hang. Workers finish their current job after the
        # deadline, so allow a generous margin for slow assets.
        for w in workers:
            w.join(max(0.0, deadline + 300.0 - time.time()))
        hung = [w.name for w in workers if w.is_alive()]
        if hung:
            print('workers still running, likely deadlocked: %s (seed %d)'
                  % (hung, seed))
            sys.stdout.flush()
            os._exit(1)
        threadedSeconds = time.time() - threadedStart

        total = sum(counts)
        print('serial: %d jobs in %.1fs; threaded: %d jobs in %.1fs '
              '(%.1f vs %.1f jobs/s)'
              % (len(jobs), serialSeconds, total, threadedSeconds,
                 len(jobs) / max(serialSeconds, 1e-9),
                 total / max(threadedSeconds, 1e-9)))
        self.assertEqual(failures, [], 'seed %d' % seed)
        self.assertGreater(total, 0)


if __name__ == '__main__':
    unittest.main()
