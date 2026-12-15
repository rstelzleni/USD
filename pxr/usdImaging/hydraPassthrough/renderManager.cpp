#include "renderManager.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <vector>
#include "mesh.h"

#include "instancer.h"

#include "pxr/usdImaging/hydraPassthrough/renderDelegate.h"
#include "pxr/usdImaging/usdImaging/stageSceneIndex.h"

#include "pxr/imaging/hd/mergingSceneIndex.h"
#include "pxr/imaging/hd/sceneIndexObserver.h"
#include "pxr/imaging/hd/rendererPluginRegistry.h"
#include "pxr/imaging/hd/rprim.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/usd/sdf/schema.h"
#include "pxr/imaging/hdsi/legacyDisplayStyleOverrideSceneIndex.h"



PXR_NAMESPACE_OPEN_SCOPE

namespace {

// Hydra keeps process-wide registries that it changes without a lock when
// render delegates, render indices and scene indices are created or
// destroyed:
// - HfPluginRegistry reference-counts plugins with a plain int and
//   creates or deletes the shared plugin instance when the count leaves
//   or reaches 0 (Hf_PluginEntry::IncRefCount/DecRefCount), so a manager
//   being cleaned up can delete a renderer plugin another manager's
//   delegate handle still uses.
// - HdSceneIndexNameRegistry is a global map every new render index adds
//   to (HdSceneIndexAdapterSceneDelegate's constructor).
// Managers on different threads therefore build and tear down their Hydra
// objects under this lock; rendering itself runs concurrently. Take it
// only with the GIL released: its holder may need the GIL (releasing the
// last reference to a stage that Python created), so a thread holding the
// GIL must never wait for it.
std::mutex &
_HydraGlobalsMutex()
{
    static std::mutex mutex;
    return mutex;
}

} // anonymous namespace

HdPassthroughRenderManager::~HdPassthroughRenderManager() {
    Cleanup();
}

void HdPassthroughRenderManager::Initialize(const RenderSettings& settings) {
    TF_PY_ALLOW_THREADS_IN_SCOPE();
    const std::lock_guard<std::mutex> lock(_HydraGlobalsMutex());

    // This is basically blind data for our use
    _driver = {TfToken("HdPassthroughDriver"), VtValue()};

    // Scene delegate ID is used to indentify our scene index. So, all
    // paths in the renderer will be preceded with this.
    _sceneDelegateId = GetSceneDelegateId();

    // The default refine level for all prims; see _InsertSceneIndices.
    _refineLevel = settings.refineLevel;

    // Instantiate our render delegate and associated render indices
    if (!_SetRendererPlugin(TfToken("HydraPassthroughRendererPlugin"))) {
        TF_CODING_ERROR("Failed to set renderer plugin.");
        return;
    }

    // Create our render engine
    _engine = std::make_unique<HdEngine>();

    if (!_CreateRenderTasks()) {
        _engine = nullptr;
    }
}

/*static*/
SdfPath HdPassthroughRenderManager::GetSceneDelegateId() {
    return SdfPath("/HdPassthroughSceneDelegate");
}

namespace {

// Collects dirtied locators from a scene index.
class _DirtyCollector final : public HdSceneIndexObserver {
public:
    void PrimsAdded(const HdSceneIndexBase &,
                    const AddedPrimEntries &) override {}
    void PrimsRemoved(const HdSceneIndexBase &,
                      const RemovedPrimEntries &) override {}
    void PrimsRenamed(const HdSceneIndexBase &,
                      const RenamedPrimEntries &) override {}
    void PrimsDirtied(const HdSceneIndexBase &,
                      const DirtiedPrimEntries &entries) override {
        for (const DirtiedPrimEntry &entry : entries) {
            dirtied[entry.primPath].insert(entry.dirtyLocators);
        }
    }

    std::map<SdfPath, HdDataSourceLocatorSet> dirtied;
};

const SdfPath &
_RenderTaskPrefix()
{
    static const SdfPath taskId("/HdPassthroughRenderManager/RenderTask");
    return taskId;
}
} // anonymous namespace

bool HdPassthroughRenderManager::_CreateRenderTasks() {
    // The render tasks don't depend on the stage or the time, so they are
    // created once per manager. Creating them per Render() call inserted a
    // new task controller scene index every frame.
    _taskControllerSceneIndex = HdxTaskControllerSceneIndex::New({
        _RenderTaskPrefix(), // prefix
        [](const TfToken &name) {
            // Just stub this out for our usage. If we add aov support
            // this is one place we'll need an update. Note that this
            // can be something like 
            // AovDescriptorCallback(HdRenderDelegate::GetDefaultAovDescriptor)
            return HdAovDescriptor();
        },
        false, // isForStorm
        false  // gpuEnabled
        });
    if (!_taskControllerSceneIndex) {
        TF_CODING_ERROR("Failed to create task controller scene index.");
        return false;
    }
    _renderIndex->InsertSceneIndex(
        _taskControllerSceneIndex,
        _RenderTaskPrefix(),
        /* needsPrefixing = */ false);

    // Set the render collection
    // subdivide by default, for now, I guess.
    HdReprSelector reprSelector = HdReprSelector(HdReprTokens->refined);
    const TfToken collectionName = HdTokens->geometry;
    HdRprimCollection collection = HdRprimCollection(collectionName, reprSelector);
    const SdfPathVector paths = {
        _sceneDelegateId, // This is equivalent to SdfPath(/)  in this context
    };
    collection.SetRootPaths(paths);
    _taskControllerSceneIndex->SetCollection(collection);

    // Tags can include guides, proxies, etc.
    TfTokenVector renderTags{
        HdRenderTagTokens->geometry
    };
    _taskControllerSceneIndex->SetRenderTags(renderTags);
    // Includes things like culling style, override color, camera lights, etc.
    // Use defaults for now
    HdxRenderTaskParams params;
    _taskControllerSceneIndex->SetRenderParams(params);
    return true;
}

/*static*/
UsdTimeCode HdPassthroughRenderManager::GetCanonicalTime(
    const UsdStageRefPtr& stage)
{
    if (stage && stage->HasAuthoredMetadata(SdfFieldKeys->StartTimeCode)) {
        return UsdTimeCode(stage->GetStartTimeCode());
    }
    return UsdTimeCode::EarliestTime();
}

void HdPassthroughRenderManager::Render(const UsdStageRefPtr& stage) {
    Render(stage, GetCanonicalTime(stage));
}

void HdPassthroughRenderManager::Render(const UsdStageRefPtr& stage,
                                        UsdTimeCode time) {
    if (!stage) {
        TF_CODING_ERROR("No stage provided for rendering.");
        return;
    }

    if (!_engine || !_renderIndex || !_sceneIndex || !_stageSceneIndex ||
            !_taskControllerSceneIndex) {
        TF_CODING_ERROR("Render engine or index not initialized.");
        return;
    }

    TF_PY_ALLOW_THREADS_IN_SCOPE();

    // _hasStage, not _stage: a previous stage may have expired since.
    if (!_hasStage || _stage != UsdStagePtr(stage)) {
        if (_hasStage) {
            // A new stage gets new scene indices. Switching the stage scene
            // index's stage isn't enough: its removal notice is for "/",
            // which reaches the render index as the scene delegate prefix,
            // a path it never added, so the old stage's prims would stay;
            // and the native instancing scene indices downstream keep
            // state from the old stage.
            // No known registry is touched here; locked to keep all scene
            // index building under the one rule. See _HydraGlobalsMutex.
            const std::lock_guard<std::mutex> lock(_HydraGlobalsMutex());
            _renderIndex->RemoveSceneIndex(_sceneIndex);
            _InsertSceneIndices();
        }
        _stageSceneIndex->SetStage(stage);
        _stage = stage;
        _hasStage = true;
    } else {
        // Edits to the stage since the last render (USD change notices are
        // queued until applied).
        _stageSceneIndex->ApplyPendingUpdates();
    }
    // A new stage resets the stage scene index's time to EarliestTime, so
    // set the time after.
    _stageSceneIndex->SetTime(time);

    _engine->Execute(_renderIndex.get(),
                     _taskControllerSceneIndex->GetRenderingTaskPaths());

    // Once per stage, find which data is time-varying, so that extraction
    // can keep meshes with animated vertex data out of welding no matter
    // which frames are rendered later.
    if (_probedStage != UsdStagePtr(stage)) {
        _ProbeTimeVaryingData(time);
        _probedStage = stage;
    }

    // Native instance origins are not visible to the render delegate (they
    // are not rprims), so gather them from the scene index here.
    HydraPassthroughInstancer::PopulateInstancerOrigins(
            _sceneIndex, GetRenderData(), _sceneDelegateId);
}

void HdPassthroughRenderManager::RenderAnimation(
    const UsdStageRefPtr& stage, double start, double end, double stride)
{
    if (!(stride > 0.0)) {
        TF_CODING_ERROR("RenderAnimation stride must be positive, got %g",
                        stride);
        return;
    }
    if (end < start) {
        TF_CODING_ERROR("RenderAnimation end %g is before start %g",
                        end, start);
        return;
    }

    Render(stage);
    if (!_stageSceneIndex || !_taskControllerSceneIndex) {
        return;
    }

    HydraPassthroughRenderDataRefPtr renderData = GetRenderData();
    // start, start + stride, ..., and always end itself: every track's
    // frames include the request's endpoints, so adjacent ranges can be
    // interpolated across the seam. A last sample within 1e-3 * stride of
    // end already stands for it; adding end too would make a near-zero
    // interval.
    const size_t count =
        static_cast<size_t>(std::floor((end - start) / stride + 1e-9)) + 1;
    std::vector<double> times;
    times.reserve(count + 1);
    for (size_t k = 0; k < count; ++k) {
        times.push_back(start + k * stride);
    }
    if (end - times.back() > 1e-3 * stride) {
        times.push_back(end);
    }

    renderData->BeginRecording();
    {
        TF_PY_ALLOW_THREADS_IN_SCOPE();
        for (const double time : times) {
            renderData->BeginFrame(time);
            _stageSceneIndex->SetTime(UsdTimeCode(time));
            _engine->Execute(_renderIndex.get(),
                             _taskControllerSceneIndex->GetRenderingTaskPaths());
        }
    }
    renderData->EndRecording();

    for (const SdfPath &id : renderData->GetTopologyChangedIds()) {
        TF_WARN("HydraPassthrough: the topology of %s changes over time. "
                "Time-varying topology is not supported; holding its base "
                "topology and vertex data.", id.GetText());
    }
}

void HdPassthroughRenderManager::_ProbeTimeVaryingData(UsdTimeCode time)
{
    // The stage scene index dirties exactly its time-varying data sources
    // when the time changes, whatever the new time is, and only those it
    // has populated, which the sync above did. So moving to another time
    // and back, without syncing, reports the time-varying locators of
    // every prim. The prims stay dirty; the next sync re-reads them at
    // `time`, which gives the values already published.
    HdSceneIndexBaseRefPtr terminal = _renderIndex->GetTerminalSceneIndex();
    _DirtyCollector collector;
    terminal->AddObserver(HdSceneIndexObserverPtr(&collector));
    // Re-dirty every time dependency without moving the time (stepping to
    // a probe time and back fails when the time has no distinct neighbour,
    // e.g. EarliestTime, the canonical time of stages without a
    // startTimeCode).
    _stageSceneIndex->SetTime(time, /* forceDirtyingTimeDeps = */ true);
    terminal->RemoveObserver(HdSceneIndexObserverPtr(&collector));

    std::map<SdfPath, HdDataSourceLocatorSet> timeVarying(
        collector.dirtied.begin(), collector.dirtied.end());
    GetRenderData()->SetTimeVaryingLocators(std::move(timeVarying));
}

std::map<std::string, size_t>
HdPassthroughRenderManager::GetDebugCounts() const {
    std::map<std::string, size_t> counts{{"tasks", 0}, {"drawItems", 0}};
    if (!_renderIndex) {
        return counts;
    }

    // Find the render index's merging scene index and count its inputs.
    std::vector<HdSceneIndexBaseRefPtr> pending{
        _renderIndex->GetTerminalSceneIndex()};
    while (!pending.empty()) {
        HdSceneIndexBaseRefPtr si = pending.back();
        pending.pop_back();
        if (auto merging = TfDynamic_cast<HdMergingSceneIndexRefPtr>(si)) {
            counts["tasks"] = merging->GetInputScenes().size();
            break;
        }
        if (auto filtering =
                TfDynamic_cast<HdFilteringSceneIndexBaseRefPtr>(si)) {
            for (auto const &input : filtering->GetInputScenes()) {
                pending.push_back(input);
            }
        }
    }

    for (SdfPath const &id : _renderIndex->GetRprimIds()) {
        if (auto mesh = dynamic_cast<HydraPassthroughMesh const *>(
                _renderIndex->GetRprim(id))) {
            counts["drawItems"] += mesh->GetDrawItemCount();
        }
    }
    return counts;
}

void HdPassthroughRenderManager::Cleanup()
{
    // Freeing a large render index takes a while, and holding the GIL
    // during Hydra teardown can deadlock with Hydra threads that need it
    // (see UsdImagingGLEngine's destructor).
    TF_PY_ALLOW_THREADS_IN_SCOPE();
    const std::lock_guard<std::mutex> lock(_HydraGlobalsMutex());

    // Destroy objects in opposite order of construction.
    _engine = nullptr;

    if (_renderIndex && _taskControllerSceneIndex) {
        _renderIndex->RemoveSceneIndex(_taskControllerSceneIndex);
    }
    _taskControllerSceneIndex = nullptr;

    if (_renderIndex && _sceneIndex) {
        _renderIndex->RemoveSceneIndex(_sceneIndex);
        _stageSceneIndex = nullptr;
        _sceneIndex = nullptr;
    }

    _renderIndex = nullptr;
    _renderDelegate = nullptr;
    // The probe's results lived in the render delegate's render data.
    _probedStage = UsdStagePtr();
    _stage = UsdStagePtr();
    _hasStage = false;
}

HydraPassthroughRenderDataRefPtr HdPassthroughRenderManager::GetRenderData() const {
    auto rd = dynamic_cast<HydraPassthroughRenderDelegate*>(_renderDelegate.Get());
    if (!rd) {
        TF_CODING_ERROR("Render delegate is not a HydraPassthroughRenderDelegate.");
        return nullptr;
    }
    return rd->GetRenderData();
}

bool HdPassthroughRenderManager::_SetRendererPlugin(const TfToken& id) {
    HdRendererPluginRegistry &registry =
        HdRendererPluginRegistry::GetInstance();

    // Creating a delegate can load a plugin; let other Python threads run
    // (UsdImagingGLEngine does the same).
    TF_PY_ALLOW_THREADS_IN_SCOPE();

    _renderDelegate = registry.CreateRenderDelegate(id);
    if (!_renderDelegate) {
        return false;
    }

    // Scene prims are inserted under _sceneDelegateId; the delegate uses
    // this prefix to exclude internal prims (like the render task's
    // camera) from its output.
    _renderDelegate->SetRenderSetting(
        HydraPassthroughRenderSettingsTokens->scenePathPrefix,
        VtValue(_sceneDelegateId));

    // If a delegate exists already we need to destroy hydra memory here

    // Need a unique id string
    const std::string renderInstanceId =
        TfStringPrintf("HdPassthroughRenderManager_%s_%p",
            _renderDelegate.GetPluginId().GetText(),
            (void *) _renderDelegate.Get());

    // Set up the scene globals scene index, SGSI

    // Recreate the render index
    _renderIndex.reset(
        HdRenderIndex::New(
            _renderDelegate.Get(), {&_driver}, renderInstanceId));

    _InsertSceneIndices();

    return true;
}

void HdPassthroughRenderManager::_InsertSceneIndices() {
    // Set up scene indices. We could provide a stage in this info object
    //
    // Note that this supports selection and things we don't need. Also, this
    // is where we have a dependency on UsdImaging. If we wrote our own scene
    // indices we could avoid this.
    UsdImagingCreateSceneIndicesInfo info;
    const UsdImagingSceneIndices sceneIndices =
        UsdImagingCreateSceneIndices(info);

    _stageSceneIndex = sceneIndices.stageSceneIndex;

    HdsiLegacyDisplayStyleOverrideSceneIndexRefPtr displayStyle =
        HdsiLegacyDisplayStyleOverrideSceneIndex::New(
            sceneIndices.finalSceneIndex);
    // Set the default refine level for all prims
    HdsiLegacyDisplayStyleOverrideSceneIndex::OptionalInt defaultRefineLevel;
    defaultRefineLevel.hasValue = true;
    defaultRefineLevel.value = _refineLevel;
    displayStyle->SetRefineLevel(defaultRefineLevel);
    _sceneIndex = displayStyle;

    _renderIndex->InsertSceneIndex(_sceneIndex, _sceneDelegateId);
}

PXR_NAMESPACE_CLOSE_SCOPE
