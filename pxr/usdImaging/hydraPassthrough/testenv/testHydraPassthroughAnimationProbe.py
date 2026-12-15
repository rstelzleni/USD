#!/pxrpythonsubst
#
# The time-varying probe decides which meshes are vertex-animated, and so
# which are excluded from welding. Cases the frozen animation harness
# doesn't cover.

from pxr import Gf, HydraPassthrough, Sdf, Usd, UsdGeom, UsdLux, UsdShade, Vt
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

    def _has_time_varying_data(self, stage):
        """HasTimeVaryingData from the live render data and from each kind
        of extracted copy, which must agree, and from copies still held
        after Cleanup (the server's pattern). Also checks the flag against
        a RenderAnimation of frames 1-2: false must mean no tracks."""
        m = HydraPassthrough.RenderManager()
        m.Initialize(_settings())
        copies = []
        try:
            data = m.GetRenderData()
            self.assertFalse(data.HasTimeVaryingData())  # nothing rendered
            m.Render(stage)
            live = data.HasTimeVaryingData()
            copies = [data.ExtractRenderDataCopy(),
                      data.ExtractDeindexedRenderDataCopy(),
                      data.ExtractWeldedRenderDataCopy()]
            m.RenderAnimation(stage, 1.0, 2.0, 1.0)
            self.assertEqual(data.HasTimeVaryingData(), live)
            trackCount = data.ExtractAnimationCopy('welded').GetTrackCount()
        finally:
            m.Cleanup()
        for copy in copies:
            self.assertEqual(copy.HasTimeVaryingData(), live)
        if not live:
            self.assertEqual(trackCount, 0)
        return live, trackCount

    def _assert_animated(self, stage):
        live, trackCount = self._has_time_varying_data(stage)
        self.assertTrue(live)
        self.assertGreater(trackCount, 0)

    @staticmethod
    def _static_stage():
        stage = Usd.Stage.CreateInMemory()
        stage.SetStartTimeCode(1)
        _quad_pair(stage, '/Quad')
        # A default-only xform op and a single time sample don't vary.
        UsdGeom.Xform.Define(stage, '/Xf').AddTranslateOp().Set(
            Gf.Vec3d(1, 2, 3))
        _quad_pair(stage, '/Xf/Quad')
        UsdGeom.Xform.Define(stage, '/One').AddTranslateOp().Set(
            Gf.Vec3d(1, 2, 3), 1.0)
        _quad_pair(stage, '/One/Quad')
        return stage

    @staticmethod
    def _two_samples(attr, a, b):
        attr.Set(a, 1.0)
        attr.Set(b, 2.0)

    def test_HasTimeVaryingDataStatic(self):
        live, _ = self._has_time_varying_data(self._static_stage())
        self.assertFalse(live)

    def test_HasTimeVaryingDataMeshes(self):
        self._assert_animated(_stage_without_start_time())

        # Only an ancestor's transform is animated.
        stage = Usd.Stage.CreateInMemory()
        op = UsdGeom.Xform.Define(stage, '/Xf').AddTranslateOp()
        self._two_samples(op, Gf.Vec3d(0, 0, 0), Gf.Vec3d(1, 0, 0))
        _quad_pair(stage, '/Xf/Quad')
        self._assert_animated(stage)

        # Only visibility is animated.
        stage = Usd.Stage.CreateInMemory()
        mesh = _quad_pair(stage, '/Quad')
        self._two_samples(mesh.CreateVisibilityAttr(),
                          UsdGeom.Tokens.inherited, UsdGeom.Tokens.invisible)
        self._assert_animated(stage)

        # Conservative: samples that are all equal count, with no tracks.
        stage = Usd.Stage.CreateInMemory()
        op = UsdGeom.Xform.Define(stage, '/Xf').AddTranslateOp()
        self._two_samples(op, Gf.Vec3d(1, 0, 0), Gf.Vec3d(1, 0, 0))
        _quad_pair(stage, '/Xf/Quad')
        live, trackCount = self._has_time_varying_data(stage)
        self.assertTrue(live)
        self.assertEqual(trackCount, 0)

    def test_HasTimeVaryingDataOtherPrims(self):
        # Animation that is only on a camera, a light, a material or a
        # point instancer counts too.
        stage = Usd.Stage.CreateInMemory()
        _quad_pair(stage, '/Quad')
        camera = UsdGeom.Camera.Define(stage, '/Camera')
        self._two_samples(camera.CreateFocalLengthAttr(), 35.0, 50.0)
        self._assert_animated(stage)

        stage = Usd.Stage.CreateInMemory()
        _quad_pair(stage, '/Quad')
        light = UsdLux.SphereLight.Define(stage, '/Light')
        self._two_samples(light.CreateIntensityAttr(), 1.0, 2.0)
        self._assert_animated(stage)

        stage = Usd.Stage.CreateInMemory()
        mesh = _quad_pair(stage, '/Quad')
        mat = UsdShade.Material.Define(stage, '/Mat')
        shader = UsdShade.Shader.Define(stage, '/Mat/Surface')
        shader.CreateIdAttr('UsdPreviewSurface')
        self._two_samples(
            shader.CreateInput('roughness', Sdf.ValueTypeNames.Float),
            0.1, 0.9)
        mat.CreateSurfaceOutput().ConnectToSource(
            shader.ConnectableAPI(), 'surface')
        UsdShade.MaterialBindingAPI.Apply(mesh.GetPrim()).Bind(mat)
        self._assert_animated(stage)

        stage = Usd.Stage.CreateInMemory()
        instancer = UsdGeom.PointInstancer.Define(stage, '/Instancer')
        _quad_pair(stage, '/Instancer/Proto')
        instancer.CreatePrototypesRel().AddTarget('/Instancer/Proto')
        instancer.CreateProtoIndicesAttr().Set(Vt.IntArray([0, 0]))
        self._two_samples(instancer.CreatePositionsAttr(),
                          Vt.Vec3fArray([(0, 0, 0), (2, 0, 0)]),
                          Vt.Vec3fArray([(0, 1, 0), (2, 1, 0)]))
        self._assert_animated(stage)

    def test_HasTimeVaryingDataFollowsStage(self):
        # A reused manager reports on the stage it rendered last, and a
        # manager initialized again starts over.
        static, animated = self._static_stage(), _stage_without_start_time()
        m = HydraPassthrough.RenderManager()
        m.Initialize(_settings())
        try:
            for stage, expected in ((animated, True), (static, False),
                                    (animated, True)):
                m.Render(stage)
                self.assertEqual(m.GetRenderData().HasTimeVaryingData(),
                                 expected)
                self.assertEqual(m.GetRenderData()
                                 .ExtractRenderDataCopy()
                                 .HasTimeVaryingData(), expected)
            m.Cleanup()
            m.Initialize(_settings())
            self.assertFalse(m.GetRenderData().HasTimeVaryingData())
            m.Render(animated)
            self.assertTrue(m.GetRenderData().HasTimeVaryingData())
        finally:
            m.Cleanup()

if __name__ == '__main__':
    unittest.main()
