#ifndef PXR_USD_IMAGING_HYDRA_PASSTHROUGH_ANIMATION_PACKAGING_UTIL_H
#define PXR_USD_IMAGING_HYDRA_PASSTHROUGH_ANIMATION_PACKAGING_UTIL_H

#include "pxr/pxr.h"

#include "pxr/usdImaging/hydraPassthrough/renderData.h"

#include "pxr/usd/sdf/path.h"

#include <functional>
#include <optional>


PXR_NAMESPACE_OPEN_SCOPE

namespace HydraPassthroughAnimationPackagingUtil
{

using GetMeshCB = std::function<
    std::optional<HydraPassthroughRenderData::MeshData>(const SdfPath &)>; 

/// Helper function that traverses and processes animated tracks specified in
/// the provided FrameSamples list.
///
/// mode is "raw", "deindexed" or "welded": vertex data is in the layout of the
/// matching Extract*RenderDataCopy (welded tracks reuse the base mesh's weld
/// mapping; vertex-animated meshes are deindexed in both).
///
/// frames specifies the tracks and frames to process. The topologyChanged set
/// is the set of meshes with topology changes we need to account for. fetchMesh
/// is a callback for getting MeshData.
///
/// Note that fetchMesh should be thread safe.
///
/// The returned AnimationData is packaged and ready for clients to consume,
/// including any RLE compression we might do at this stage.
HydraPassthroughRenderData::AnimationData
ExtractAnimationCopy(
    const TfToken& mode,
    const HydraPassthroughRenderData::RenderData& base,
    const HydraPassthroughRenderData::RenderData& layout,
    const std::vector<HydraPassthroughRenderData::FrameSamples>& frames,
    const std::set<SdfPath>& topologyChanged,
    GetMeshCB fetchMesh);

}; // HydraPassthroughAnimationPackagingUtil

PXR_NAMESPACE_CLOSE_SCOPE

#endif // PXR_USD_IMAGING_HYDRA_PASSTHROUGH_ANIMATION_PACKAGING_UTIL_H
