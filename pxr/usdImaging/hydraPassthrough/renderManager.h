#pragma once

#include "pxr/pxr.h"

#include "pxr/usdImaging/usdImaging/sceneIndices.h"

#include "pxr/imaging/hd/driver.h"
#include "pxr/imaging/hd/engine.h"
#include "pxr/imaging/hd/pluginRenderDelegateUniqueHandle.h"
#include "pxr/imaging/hdx/taskControllerSceneIndex.h"

#include "pxr/usd/sdf/path.h"
#include "pxr/usd/usd/stage.h"
#include "pxr/usd/usd/timeCode.h"

#include <map>
#include <string>

#include "pxr/base/tf/declarePtrs.h"

PXR_NAMESPACE_OPEN_SCOPE

TF_DECLARE_REF_PTRS(HydraPassthroughRenderData);

class HdPassthroughRenderManager {
public:
    HdPassthroughRenderManager() = default;
    ~HdPassthroughRenderManager();

    // We could add a repr description parameter, but we're missing some of the
    // machinery from HdSt to make that work. Currently we are always using
    // HdReprTokens->refined. To see what needs to be done to add more reprs,
    // see HdRenderIndex::_ConfigureReprs() for what each repr token sets, then
    // search in HdSt to see where these values are checked.
    //
    // If we want to enable flat normals, unsubdivided meshes, wireframe, points,
    // etc. this is the place to do it.

    struct RenderSettings {
        RenderSettings() : refineLevel(0) {}
        int refineLevel;
    };

    // Initialize the render manager
    void Initialize(const RenderSettings& settings = RenderSettings());

    // Render the stage at its canonical time (see GetCanonicalTime).
    void Render(const UsdStageRefPtr& stage);

    // Render the stage at the given time. Repeated calls on one manager
    // re-sync only what changed: the stage scene index dirties exactly its
    // time-varying data when the time changes.
    void Render(const UsdStageRefPtr& stage, UsdTimeCode time);

    // Render the base (as Render(stage)), then record animation for the
    // time codes start, start + stride, ... and end (always included, even
    // when the stride does not land on it, so tracks carry both endpoints;
    // a last sample within 1e-3 * stride of end stands in for it).
    // Each frame re-syncs only time-varying data.
    // The render data keeps the base render; the recorded frames are read
    // with HydraPassthroughRenderData::ExtractAnimationCopy. Meshes with
    // time-varying topology get a warning and hold their base topology.
    void RenderAnimation(const UsdStageRefPtr& stage,
                         double start, double end, double stride = 1.0);

    // The time the base render is evaluated at: startTimeCode when the
    // stage authors one, else UsdTimeCode::EarliestTime(). Never depends
    // on a requested animation range, so base renders are cacheable.
    static UsdTimeCode GetCanonicalTime(const UsdStageRefPtr& stage);

    // Cleanup resources
    void Cleanup();

    // Debug only: counters for checking that repeated renders don't
    // accumulate state. "tasks" is the number of scene indices merged into
    // the render index; "drawItems" is the total draw item count over all
    // rprims. Not a stable API.
    std::map<std::string, size_t> GetDebugCounts() const;

    HydraPassthroughRenderDataRefPtr GetRenderData() const;

    static SdfPath GetSceneDelegateId();

private:

    // _SetRendererPlugin, _CreateRenderTasks and _InsertSceneIndices build
    // Hydra objects: call them with _HydraGlobalsMutex held (see
    // renderManager.cpp).
    bool _SetRendererPlugin(const TfToken& id);
    bool _CreateRenderTasks();
    // Create the stage scene index and the chain on top of it, and insert
    // it into the render index.
    void _InsertSceneIndices();
    void _ProbeTimeVaryingData(UsdTimeCode time);

    // The stage whose time-varying data was last probed; see Render.
    UsdStagePtr _probedStage;

    // The stage the stage scene index holds. _hasStage says whether it
    // holds one at all, even if that stage has since expired.
    UsdStagePtr _stage;
    bool _hasStage = false;

    // RenderSettings::refineLevel, applied to each new scene index chain.
    int _refineLevel = 0;

    SdfPath _sceneDelegateId;
    UsdImagingStageSceneIndexRefPtr _stageSceneIndex;
    HdSceneIndexBaseRefPtr _sceneIndex;
    HdxTaskControllerSceneIndexRefPtr _taskControllerSceneIndex;
    HdDriver _driver;
    std::unique_ptr<HdRenderIndex> _renderIndex;
    HdPluginRenderDelegateUniqueHandle _renderDelegate;

    // There is one engine per render manager. Only one Execute() may run
    // against a render index at a time; each manager has its own render
    // index and delegate, so managers render concurrently without locking.
    // Building and tearing down the Hydra objects does touch Hydra's global
    // registries, so that is serialized (see _HydraGlobalsMutex in
    // renderManager.cpp).
    std::unique_ptr<HdEngine> _engine;
};

PXR_NAMESPACE_CLOSE_SCOPE
