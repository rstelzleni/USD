#ifndef PXR_USD_IMAGING_HYDRA_PASSTHROUGH_ANIMATION_PACKAGING_UTIL_H
#define PXR_USD_IMAGING_HYDRA_PASSTHROUGH_ANIMATION_PACKAGING_UTIL_H

#include "pxr/pxr.h"

#include "pxr/usdImaging/hydraPassthrough/renderData.h"

#include "pxr/usd/sdf/path.h"

#include <functional>
#include <optional>
#include <set>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

namespace HydraPassthroughAnimationPackagingUtil
{

/// Returns the current raw (unpackaged) MeshData for a mesh id, or nullopt
/// if the mesh no longer exists.
using GetMeshCB = std::function<
    std::optional<HydraPassthroughRenderData::MeshData>(const SdfPath &)>;

/// Pivots recorded frame samples into per-property animation tracks, ready
/// for clients to consume.
///
/// \p base is the raw base render data the samples apply to (as returned by
/// ExtractRenderDataCopy). Objects that are not in \p base get no tracks.
///
/// \p frames are the recorded samples, in time order. Meshes in
/// \p topologyChanged get no vertex tracks: their base topology and vertex
/// data are held for the whole range.
///
/// Vertex data is laid out as the matching Extract*RenderDataCopy lays it
/// out. If \p deindex is false it is raw (indexed); otherwise it is
/// deindexed, and if \p weldLayout is non-null it is further welded using
/// each mesh's weld mapping from \p weldLayout (the result of
/// ExtractWeldedRenderDataCopy). Vertex-animated meshes are deindexed in
/// the welded layout too.
///
/// \p getMesh is called once per animated mesh, serially, from the calling
/// thread; it should take whatever locks guard the mesh data.
///
/// Tracks whose values match the base (within the dedupe tolerance) are
/// dropped, and tracks that are constant over the range collapse to one
/// held sample. See HydraPassthroughRenderData::AnimationTrack.
///
/// The caller validates its inputs; this function does not report errors.
HydraPassthroughRenderData::AnimationData
PackageAnimation(
    const HydraPassthroughRenderData::RenderData& base,
    const std::vector<HydraPassthroughRenderData::FrameSamples>& frames,
    const std::set<SdfPath>& topologyChanged,
    bool deindex,
    const HydraPassthroughRenderData::RenderData* weldLayout,
    const GetMeshCB& getMesh);

/// One value per frame for \p track, rebuilt from its flat buffer when it
/// has one; see HydraPassthroughRenderData::AnimationTrack::GetValues.
std::vector<VtValue>
UnpackTrackValues(const HydraPassthroughRenderData::AnimationTrack& track);

} // namespace HydraPassthroughAnimationPackagingUtil

PXR_NAMESPACE_CLOSE_SCOPE

#endif // PXR_USD_IMAGING_HYDRA_PASSTHROUGH_ANIMATION_PACKAGING_UTIL_H
