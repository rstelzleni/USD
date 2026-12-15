set(PXR_PREFIX pxr/usdImaging)
set(PXR_PACKAGE hydraPassthrough)

# Note that usdImaging adds a dependency on libX11 and libGL. The
# dependency is transitive, one offending lib is glf, I'm not sure
# what pulls that in, but usdImaging is the root of the tree.
#
# Ultimately, these dependencies add hundreds of MB to the final package.
#
# It's only used for scene indices, we should be able to reimplement
# those into this lib, but that also requires a lot of prim adapters
# that usdImaging also provides. This amounts to a large amount of code
# duplication. It still might be worth it, but for now I'm using
# usdImaging just to get moving.
#
pxr_library(hydraPassthrough
    LIBRARIES
        gf
        tf
        hd
        hdsi
        hdx
        sdf
        usd
        usdImaging

    PUBLIC_CLASSES
        computation
        computationInputs
        computationUtil
        constantVtBufferSource
        extCompPrimvarBufferSource
        fvarTopologyTracker
        hdTypeUtil
        implicitSurfaceSceneIndexPlugin
        instancer
        light
        material
        materialParam
        mesh
        meshPackagingUtil
        meshTopology
        meshUtil
        normalComputations
        primUtil
        quadrangulate
        renderData
        renderDelegate
        renderManager
        rendererPlugin
        renderPass
        resourceRegistry
        subdivision
        textureDescriptor
        triangulate
        unboundMaterialPruningSceneIndexPlugin
        valueDescriptor
        vertexAdjacency

    PRIVATE_CLASSES
        animationPackagingUtil

    PUBLIC_HEADERS
        api.h
        renderParam.h

    PYMODULE_CPPFILES
        module.cpp
        wrapMaterialParam.cpp
        wrapRenderData.cpp
        wrapRenderManager.cpp
        wrapTextureDescriptor.cpp
        wrapValueDescriptor.cpp

    PYMODULE_FILES
        __init__.py

    RESOURCE_FILES
        plugInfo.json
)

pxr_build_test(testHydraPassthroughValueDescriptor
    LIBRARIES
        tf
        gf
        vt
        hydraPassthrough
    CPPFILES
        testenv/testHydraPassthroughValueDescriptor.cpp
)

pxr_test_scripts(
    testenv/testHydraPassthroughCameraData.py
    testenv/testHydraPassthroughConcurrency.py
    testenv/testHydraPassthroughForceQuadrangulate.py
    testenv/testHydraPassthroughGeomSubsets.py
    testenv/testHydraPassthroughInstancing.py
    testenv/testHydraPassthroughLightData.py
    testenv/testHydraPassthroughMeshData.py
    testenv/testHydraPassthroughMaterialData.py
    testenv/testHydraPassthroughSkinning.py
    testenv/testHydraPassthroughSubdivision.py
    testenv/testHydraPassthroughAnimation.py
    testenv/testHydraPassthroughAnimationProbe.py
    testenv/testHydraPassthroughAnimationTracks.py
    testenv/testHydraPassthroughManagerReuse.py
)

pxr_register_test(testHydraPassthroughCameraData
    PYTHON
    COMMAND "${CMAKE_INSTALL_PREFIX}/tests/testHydraPassthroughCameraData"
    EXPECTED_RETURN_CODE 0
)

pxr_register_test(testHydraPassthroughForceQuadrangulate
    PYTHON
    COMMAND "${CMAKE_INSTALL_PREFIX}/tests/testHydraPassthroughForceQuadrangulate"
    ENV
        HD_ENABLE_FORCE_QUADRANGULATE=1
    EXPECTED_RETURN_CODE 0
)

pxr_register_test(testHydraPassthroughMeshData
    PYTHON
    COMMAND "${CMAKE_INSTALL_PREFIX}/tests/testHydraPassthroughMeshData"
    EXPECTED_RETURN_CODE 0
)

pxr_register_test(testHydraPassthroughMaterialData
    PYTHON
    COMMAND "${CMAKE_INSTALL_PREFIX}/tests/testHydraPassthroughMaterialData"
    EXPECTED_RETURN_CODE 0
)

pxr_register_test(testHydraPassthroughValueDescriptor
    COMMAND "${CMAKE_INSTALL_PREFIX}/tests/testHydraPassthroughValueDescriptor"
)

pxr_register_test(testHydraPassthroughSkinning
    PYTHON
    COMMAND "${CMAKE_INSTALL_PREFIX}/tests/testHydraPassthroughSkinning"
    EXPECTED_RETURN_CODE 0
)

pxr_register_test(testHydraPassthroughSubdivision
    PYTHON
    COMMAND "${CMAKE_INSTALL_PREFIX}/tests/testHydraPassthroughSubdivision"
    EXPECTED_RETURN_CODE 0
)

pxr_register_test(testHydraPassthroughGeomSubsets
    PYTHON
    COMMAND "${CMAKE_INSTALL_PREFIX}/tests/testHydraPassthroughGeomSubsets"
    EXPECTED_RETURN_CODE 0
)

pxr_register_test(testHydraPassthroughInstancing
    PYTHON
    COMMAND "${CMAKE_INSTALL_PREFIX}/tests/testHydraPassthroughInstancing"
    EXPECTED_RETURN_CODE 0
)

pxr_register_test(testHydraPassthroughLightData
    PYTHON
    COMMAND "${CMAKE_INSTALL_PREFIX}/tests/testHydraPassthroughLightData"
    EXPECTED_RETURN_CODE 0
)

pxr_register_test(testHydraPassthroughAnimationProbe
    PYTHON
    COMMAND "${CMAKE_INSTALL_PREFIX}/tests/testHydraPassthroughAnimationProbe"
    EXPECTED_RETURN_CODE 0
)

pxr_register_test(testHydraPassthroughAnimationTracks
    PYTHON
    COMMAND "${CMAKE_INSTALL_PREFIX}/tests/testHydraPassthroughAnimationTracks"
    EXPECTED_RETURN_CODE 0
)

pxr_register_test(testHydraPassthroughManagerReuse
    PYTHON
    COMMAND "${CMAKE_INSTALL_PREFIX}/tests/testHydraPassthroughManagerReuse"
    EXPECTED_RETURN_CODE 0
)

# Concurrent managers; a short stress run (see the test for soak settings).
# Reuses the animation harness's assets.
pxr_register_test(testHydraPassthroughConcurrency
    PYTHON
    COMMAND "${CMAKE_INSTALL_PREFIX}/tests/testHydraPassthroughConcurrency"
    TESTENV testenv/testHydraPassthroughAnimation
    ENV HDPT_STRESS_SECONDS=10
    EXPECTED_RETURN_CODE 0
)

# Animation test harness (docs/animation-plan.md stages 0-2). One test per
# stage gate; see testenv/testHydraPassthroughAnimation/HARNESS.md.
foreach(stage 0 1 2)
    pxr_register_test(testHydraPassthroughAnimation_stage${stage}
        PYTHON
        COMMAND "${CMAKE_INSTALL_PREFIX}/tests/testHydraPassthroughAnimation --stage ${stage}"
        TESTENV testenv/testHydraPassthroughAnimation
        EXPECTED_RETURN_CODE 0
    )
endforeach()
