#!/pxrpythonsubst
#
# The time-varying probe decides which meshes are vertex-animated, and so
# which are excluded from welding. Cases the frozen animation harness
# doesn't cover.

from pxr import Gf, HydraPassthrough, Sdf, Usd, UsdGeom, Vt
import unittest

PREFIX = '/HdPassthroughSceneDelegate'


def _quad_pair(stage, path):
    """Two quads sharing an edge (points 1 and 4)."""
    mesh = UsdGeom.Mesh.Define(stage, path)
    mesh.CreatePointsAttr().Set(Vt.Vec3fArray([
        (0, 0, 0), (1, 0, 0), (2, 0, 0),
        (0, 1, 0), (1, 1, 0), (2, 1, 0)]))
    mesh.CreateFaceVertexCountsAttr().Set(Vt.IntArray([4, 4]))
    mesh.CreateFaceVertexIndicesAttr().Set(Vt.IntArray([0, 1, 4, 3,
                                                        1, 2, 5, 4]))
    return mesh


def _stage_without_start_time():
    """Animated content but no startTimeCode, so the canonical time is
    UsdTimeCode.EarliestTime()."""
    stage = Usd.Stage.CreateInMemory()
    UsdGeom.Xform.Define(stage, '/World')

    _quad_pair(stage, '/World/Static')

    wobble = _quad_pair(stage, '/World/Wobble')
    points = wobble.GetPointsAttr()
    base = list(points.Get())
    points.Set(Vt.Vec3fArray(base), 1.0)
    points.Set(Vt.Vec3fArray([(x, y, 0.5) for x, y, _ in base]), 2.0)

    # A face-varying primvar that agrees on the shared edge at frame 1 (so
    # a value-keyed weld would merge those corners) and disagrees at
    # frame 2.
    fv = _quad_pair(stage, '/World/FaceVarying')
    color = UsdGeom.PrimvarsAPI(fv.GetPrim()).CreatePrimvar(
        'displayColor', Sdf.ValueTypeNames.Color3fArray,
        UsdGeom.Tokens.faceVarying)
    red, green = Gf.Vec3f(1, 0, 0), Gf.Vec3f(0, 1, 0)
    color.Set(Vt.Vec3fArray([red] * 8), 1.0)
    color.Set(Vt.Vec3fArray([red] * 4 + [green] * 4), 2.0)
    return stage


def _settings():
    return HydraPassthrough.RenderSettings()


def _meshes(render_data):
    return {str(m.id): m for m in (render_data.GetMeshByIndex(i)
                              for i in range(render_data.GetMeshCount()))}


class TestAnimationProbe(unittest.TestCase):
    def _assert_classified(self, manager):
        meshes = _meshes(manager.GetRenderData().ExtractWeldedRenderDataCopy())
        self.assertFalse(meshes[PREFIX + '/World/Static'].vertexAnimated)
        self.assertTrue(meshes[PREFIX + '/World/Wobble'].vertexAnimated)
        self.assertTrue(meshes[PREFIX + '/World/FaceVarying'].vertexAnimated)

    def test_NoStartTimeCode(self):
        stage = _stage_without_start_time()
        self.assertFalse(stage.HasAuthoredMetadata('startTimeCode'))
        m = HydraPassthrough.RenderManager()
        m.Initialize(_settings())
        try:
            m.Render(stage)
            self._assert_classified(m)
        finally:
            m.Cleanup()

    def test_WeldedTracksMatchDeindexed(self):
        # Vertex-animated meshes are deindexed in the welded layout, so
        # their welded tracks are exactly the deindexed ones.
        stage = _stage_without_start_time()
        m = HydraPassthrough.RenderManager()
        m.Initialize(_settings())
        try:
            m.RenderAnimation(stage, 1.0, 2.0, 1.0)
            data = m.GetRenderData()

            def tracks(mode):
                anim = data.ExtractAnimationCopy(mode)
                out = {}
                for i in range(anim.GetTrackCount()):
                    t = anim.GetTrack(i)
                    out[(str(t.id), t.property)] = \
                        (list(t.GetFrames()), list(t.GetValues()))
                return out

            welded, deindexed = tracks('welded'), tracks('deindexed')
            key = (PREFIX + '/World/FaceVarying', 'primvars:displayColor')
            self.assertIn(key, welded)
            self.assertEqual(welded[key], deindexed[key])
            key = (PREFIX + '/World/Wobble', 'points')
            self.assertIn(key, welded)
            self.assertEqual(welded[key], deindexed[key])
        finally:
            m.Cleanup()

    def test_ReinitializeReprobes(self):
        # Cleanup discards the render data holding the probe's results;
        # rendering the same stage after Initialize must probe again.
        stage = _stage_without_start_time()
        m = HydraPassthrough.RenderManager()
        m.Initialize(_settings())
        try:
            m.Render(stage)
            m.Cleanup()
            m.Initialize(_settings())
            m.Render(stage)
            self._assert_classified(m)
        finally:
            m.Cleanup()


if __name__ == '__main__':
    unittest.main()
