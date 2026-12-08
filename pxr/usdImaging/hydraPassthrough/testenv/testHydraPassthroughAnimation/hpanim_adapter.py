#
# EDITABLE. The only harness file implementation work may change.
#
# Adapts the HydraPassthrough implementation to the harness. It must only
# change *how data is obtained*, never what is compared: no filtering,
# rounding, reordering or fixing up of values. Every change to this file
# is called out in the stage PR.
#
# Render data is returned as Extract*RenderDataCopy results (the existing
# RenderDataStruct API); the frozen snapshot code reads those. Tracks are
# returned as Track tuples whose values may be any USD/Vt/Gf value the
# frozen code can convert with hpanim_snapshot.plain(); matrix-valued
# properties must be Gf.Matrix4d (recompose here if the wire format is
# TRS).
#
# Functions that the implementation does not support yet raise
# NotImplementedError; the harness reports those checks as NOTIMPL.

import collections

from pxr import HydraPassthrough, Usd

# hydraId: the Hydra id of the object, as in RenderData (mesh.id etc.)
# property: harness property name (HARNESS.md "Adapter contract")
# frames: list of time codes; values: one per frame
# interpolation: 'step' | 'linear'
Track = collections.namedtuple(
    'Track', 'hydraId property frames values interpolation')

MODES = ('welded', 'deindexed')

# Render data extraction mode -> animation extraction mode.
_ANIM_MODES = {'deindexed': 'deindexed', 'welded': 'welded'}


def _settings(refine_level):
    s = HydraPassthrough.RenderSettings()
    s.refineLevel = int(refine_level)
    return s


def _extract(manager, mode):
    data = manager.GetRenderData()
    if mode == 'welded':
        return data.ExtractWeldedRenderDataCopy()
    if mode == 'deindexed':
        return data.ExtractDeindexedRenderDataCopy()
    raise ValueError('unknown mode %r' % (mode,))


def render_base(stage, refine_level=0, mode='welded'):
    """Base render at the canonical time, in a new manager."""
    m = HydraPassthrough.RenderManager()
    m.Initialize(_settings(refine_level))
    try:
        m.Render(stage)
        return _extract(m, mode)
    finally:
        m.Cleanup()


def render_frame(stage, time, refine_level=0, mode='welded'):
    """Full render at one time code, in a new manager (stage 0)."""
    m = HydraPassthrough.RenderManager()
    m.Initialize(_settings(refine_level))
    try:
        m.Render(stage, Usd.TimeCode(time))
        return _extract(m, mode)
    finally:
        m.Cleanup()


def render_animation(stage, start, end, stride, refine_level=0,
                     mode='welded'):
    """Base render plus tracks for [start, end] at stride, from one
    manager. Returns (RenderDataStruct base, list[Track])."""
    if mode not in _ANIM_MODES:
        raise NotImplementedError('animation extraction in %s mode' % mode)
    m = HydraPassthrough.RenderManager()
    m.Initialize(_settings(refine_level))
    try:
        m.RenderAnimation(stage, start, end, stride)
        data = m.GetRenderData()
        base = _extract(m, mode)
        anim = data.ExtractAnimationCopy(_ANIM_MODES[mode])
        tracks = []
        for i in range(anim.GetTrackCount()):
            t = anim.GetTrack(i)
            tracks.append(Track(t.id, t.property, t.GetFrames(),
                                t.GetValues(), t.interpolation))
        return base, tracks
    finally:
        m.Cleanup()


def mapping_hashes(render_data):
    """{hydraId: str} corner-to-vertex mapping / topology hash per mesh,
    as published with the render data (stage 2)."""
    return {m.id: m.vertexLayoutHash for m in
            (render_data.GetMeshByIndex(i)
             for i in range(render_data.GetMeshCount()))}


def debug_counts(stage, renders, refine_level=0):
    """Render `renders` times with ONE manager; return a list with one
    dict per render of debug counters (at least 'tasks' and
    'drawItems'), read through the debug-only accessor (stage 0)."""
    m = HydraPassthrough.RenderManager()
    m.Initialize(_settings(refine_level))
    try:
        counts = []
        for _ in range(renders):
            m.Render(stage)
            counts.append(dict(m.GetDebugCounts()))
        return counts
    finally:
        m.Cleanup()
