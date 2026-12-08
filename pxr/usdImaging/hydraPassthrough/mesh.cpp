#include "mesh.h"
#include "instancer.h"
#include "meshUtil.h"
#include "primUtil.h"
#include "renderParam.h"
#include "resourceRegistry.h"
#include "vertexAdjacency.h"

#include "pxr/imaging/hd/extComputationUtils.h"
#include "pxr/imaging/hd/meshUtil.h"
#include "pxr/imaging/hf/diagnostic.h"

#include "pxr/base/tf/diagnosticLite.h"

PXR_NAMESPACE_OPEN_SCOPE

namespace PrimUtil = HydraPassthroughPrimUtil;
namespace MeshUtil = HydraPassthroughMeshUtil;

HydraPassthroughMesh::HydraPassthroughMesh(SdfPath const &id) 
    : HdMesh(id)
    , _topology(HdMeshTopology(), 0,
                HydraPassthroughMeshTopology::RefineModeUniform,
                HydraPassthroughMeshTopology::QuadsTriangulated)
{}

HdDirtyBits HydraPassthroughMesh::GetInitialDirtyBitsMask() const {
    return HdChangeTracker::Clean // clean is 0, so nothing dirty. I'm not sure why people usually start the list with this
//        | HdChangeTracker::InitRepr // what is this for? isn't this always done initially?
        | HdChangeTracker::DirtyPoints
        | HdChangeTracker::DirtyTopology
        | HdChangeTracker::DirtyTransform
        | HdChangeTracker::DirtyVisibility
        | HdChangeTracker::DirtyCullStyle
        | HdChangeTracker::DirtyDoubleSided
        | HdChangeTracker::DirtyDisplayStyle
        | HdChangeTracker::DirtySubdivTags
        | HdChangeTracker::DirtyPrimvar
        | HdChangeTracker::DirtyNormals
        | HdChangeTracker::DirtyMaterialId
        | HdChangeTracker::DirtyInstancer
        ;

}

HdDirtyBits HydraPassthroughMesh::_PropagateDirtyBits(HdDirtyBits bits) const {
    // No dirty bits to add
    return bits;
}

void HydraPassthroughMesh::_InitRepr(TfToken const &reprToken, HdDirtyBits *dirtyBits) {
    
    // Initialize the representation with a default Repr.
    // An rprim owns a shared data object, and it also has potentially 
    // multiple reprs. Each repr can create one or more draw items,  which
    // can share that data. These need to be initialized in _InitRepr using
    // the protected members _reprs and _sharedData.
    _ReprVector::iterator it = std::find_if(_reprs.begin(), _reprs.end(),
                                            _ReprComparator(reprToken));
    bool isNew = it == _reprs.end();

    if (isNew) {
        // One draw item per repr, created with the repr. Creating it in
        // Sync() added another draw item on every sync, so repeated renders
        // accumulated them.
        HdReprSharedPtr repr = std::make_shared<HdRepr>();
        repr->AddDrawItem(std::make_unique<HdDrawItem>(&_sharedData));
        _reprs.emplace_back(reprToken, repr);
        *dirtyBits |= HdChangeTracker::DirtyRepr;
    }
}

void HydraPassthroughMesh::Sync(HdSceneDelegate *sceneDelegate,
                      HdRenderParam *renderParam, HdDirtyBits *dirtyBits,
                      TfToken const &reprToken)
{
    auto reprIt = std::find_if(_reprs.begin(), _reprs.end(),
            _ReprComparator(reprToken));
    if (reprIt == _reprs.end()) {
        TF_CODING_ERROR("HydraPassthroughMesh::Sync: "
            "reprToken %s not found for id=%s", reprToken.GetText(),
            GetId().GetText());
        return;
    }
    HdReprSharedPtr &repr = reprIt->second;
    if (!repr) {
        TF_CODING_ERROR("HydraPassthroughMesh::Sync: "
            "reprToken %s is null for id=%s", reprToken.GetText(),
            GetId().GetText());
        return;
    }
    auto rp = dynamic_cast<HydraPassthroughRenderParam*>(renderParam);
    if (!rp) {
        TF_CODING_ERROR("HydraPassthroughMesh::Sync: "
                  "renderParam is not a HydraPassthroughRenderParam, "
                  "cannot proceed.");
        return;
    }
    HydraPassthroughRenderDataRefPtr renderData = rp->GetRenderData();

    // XXX: A mesh repr can have multiple repr decs; this is done, for example, 
    // when the drawstyle specifies different rasterizing modes between front
    // faces and back faces.
    _MeshReprConfig::DescArray descs = _GetReprDesc(reprToken);
    const HdMeshReprDesc &desc = descs[0];

    const HdDirtyBits bits = *dirtyBits;
    const SdfPath &id = GetId();

    _PopulateMeshValues(sceneDelegate, dirtyBits, desc, repr);

    if (!renderData->IsRecording()) {
        renderData->AddMesh(id, _meshData,
                            HdChangeTracker::IsTopologyDirty(bits, id));
    } else {
        // Recording animation: the render data keeps the base render, and
        // this frame's changes go to its samples. Transform, points and
        // primvars arrive through the resource registry commit; sync owns
        // visibility and instance data.
        if (HdChangeTracker::IsTopologyDirty(bits, id)) {
            // Time-varying topology is unsupported: the base topology and
            // vertex data are held, and the render manager warns.
            renderData->MarkTopologyChanged(id);
        }
        TfTokenVector fields;
        if (HdChangeTracker::IsVisibilityDirty(bits, id)) {
            fields.push_back(TfToken("visibility"));
        }
        if (HdChangeTracker::IsInstancerDirty(bits, id) ||
            HdChangeTracker::IsInstanceIndexDirty(bits, id)) {
            fields.push_back(TfToken("instance"));
        }
        renderData->AddMeshSample(id, _meshData, fields);
    }
 }

std::string
HydraPassthroughMesh::ToString() const {
    std::stringstream ss;
    ss << "HydraPassthroughMesh {" << std::endl;
    ss << "  id: " << GetId().GetText() << std::endl;
    ss << "  materialId: " << _meshData.materialId.GetText() << std::endl;
    ss << "  points: " << _meshData.points.Get<VtVec3fArray>().size() << std::endl;
    ss << "  topology: " << _topology.GetScheme().GetText() << std::endl;
    ss << "  faceVertexIndices: " << _meshData.faceVertexIndices.size() << std::endl;
    ss << "  transform: " << std::endl;
    ss << "    " << _meshData.transform[0][0] << " "<< _meshData.transform[0][1] << " "
       << _meshData.transform[0][2] << " " << _meshData.transform[0][3] << std::endl;
    ss << "    " << _meshData.transform[1][0] << " "<< _meshData.transform[1][1] << " "
       << _meshData.transform[1][2] << " " << _meshData.transform[1][3] << std::endl;
    ss << "    " << _meshData.transform[2][0] << " "<< _meshData.transform[2][1] << " "
       << _meshData.transform[2][2] << " " << _meshData.transform[2][3] << std::endl;
    ss << "    " << _meshData.transform[3][0] << " "<< _meshData.transform[3][1] << " "
       << _meshData.transform[3][2] << " " << _meshData.transform[3][3] << std::endl;
    ss << "  visible: " << (_meshData.visible ? "true" : "false") << std::endl;
    ss << "  primvars: {" << std::endl;
    for (auto const& pv : _meshData.primvars) {
        ss << "    " << pv.first.GetText() << ": ";
        ss << TfStringify(pv.second.data);
        ss << " (" << pv.second.interpolation << ")";
        ss << std::endl;
    }
    ss << "  }" << std::endl;
    ss << "}";
    return ss.str();
}

void
HydraPassthroughMesh::_PopulateMeshValues(HdSceneDelegate* sceneDelegate,
                                          HdDirtyBits*     dirtyBits,
                                          HdMeshReprDesc const &desc,
                                          HdReprSharedPtr &repr)
{
    HD_TRACE_FUNCTION();
    HF_MALLOC_TAG_FUNCTION();

    auto const& resourceRegistry = 
        std::static_pointer_cast<HydraPassthroughResourceRegistry>(
        sceneDelegate->GetRenderIndex().GetResourceRegistry());

    // Scene Delegate is currently a HdSceneIndexAdapterSceneDelegate

    SdfPath const& id = GetId();
    _meshData.id = id;
    _meshData.fvarTopologyTracker = &_fvarTopologyTracker;

    // Update our cached instancer binding, then make sure the instancer and
    // any parent instancers have synced before we read from them. Rprims
    // sync in parallel, so many meshes can request the same instancer's
    // sync concurrently; _SyncInstancerAndParents serializes those requests
    // with a mutex internal to HdInstancer and only the caller that finds
    // dirty bits does the work. Once it returns the instancer's data is
    // stable until the next frame, so reading it below needs no lock.
    _UpdateInstancer(sceneDelegate, dirtyBits);
    HdInstancer::_SyncInstancerAndParents(
        sceneDelegate->GetRenderIndex(), GetInstancerId());

    _meshData.instancerId = GetInstancerId();

    if (HdChangeTracker::IsInstancerDirty(*dirtyBits, id) ||
        HdChangeTracker::IsInstanceIndexDirty(*dirtyBits, id)) {
        if (GetInstancerId().IsEmpty()) {
            _meshData.instanceTransforms = VtMatrix4dArray();
            _meshData.instanceIndices = VtIntArray();
            _meshData.instancePrimvars.clear();
        } else {
            HdInstancer *instancer =
                sceneDelegate->GetRenderIndex().GetInstancer(GetInstancerId());
            if (TF_VERIFY(instancer)) {
                HydraPassthroughInstancer::InstanceData instanceData;
                static_cast<HydraPassthroughInstancer*>(instancer)->
                    ComputeInstanceData(GetId(), &instanceData);
                _meshData.instanceTransforms =
                    std::move(instanceData.transforms);
                _meshData.instanceIndices =
                    std::move(instanceData.instanceIndices);
                _meshData.instancePrimvars.clear();
                for (const auto &pv : instanceData.primvars) {
                    _meshData.instancePrimvars[pv.first] =
                        HydraPassthroughRenderData::PrimvarData(
                            pv.second, HdInterpolationInstance);
                }
            }
        }
    }

    if (*dirtyBits & HdChangeTracker::DirtyMaterialId) {
        _meshData.materialId = sceneDelegate->GetMaterialId(id);
        // Set material id for rprim in Hd
        SetMaterialId(_meshData.materialId);
    }

    if (HdChangeTracker::IsTopologyDirty(*dirtyBits, id)) {
        // It would be good to cache these topology objects, since they can
        // repeat across meshes in a scene. Topology has a built in hash
        // function for this. (Animation doesn't add reuse: topology is only
        // rebuilt when dirty, and time-varying topology is held.)
        MeshUtil::PopulateMeshTopology(
            this,
            id,
            sceneDelegate,
            dirtyBits,
            &_topology,
            &_fvarTopologyTracker);

        _topologyId = MeshUtil::GetTopologyHash(
                &_topology, 
                &_fvarTopologyTracker,
                MeshUtil::UseQuadIndices(
                    sceneDelegate->GetRenderIndex(),
                    sceneDelegate->GetMaterialId(id),
                    &_topology));

        // This is an Hd level concept, I'm not sure if its required for our
        // case, but doing it since it is expected
         _sharedData.fvarTopologyToPrimvarVector = 
            _fvarTopologyTracker.GetTopologyToPrimvarVector();

        // Toplogy was dirty, so we need to update the point and
        // primvar computations
        _UpdateTopologyDependentComputations(
                sceneDelegate,
                resourceRegistry,
                desc,
                repr,
                dirtyBits);
    } else if (HdChangeTracker::IsAnyPrimvarDirty(*dirtyBits, id) ||
               HdChangeTracker::IsTransformDirty(*dirtyBits, id) ||
               HdChangeTracker::IsExtentDirty(*dirtyBits, id) ||
               HdChangeTracker::IsPrimIdDirty(*dirtyBits, id)) {
        // Same sources as after a topology change, minus the topology work.
        _UpdatePrimvarComputations(
                sceneDelegate,
                resourceRegistry,
                desc,
                repr,
                dirtyBits);
    }

    if (HdChangeTracker::IsVisibilityDirty(*dirtyBits, id)) {
        // Evidently we need to trigger this on the RPrim base class
        _UpdateVisibility(sceneDelegate, dirtyBits);
        _meshData.visible = IsVisible();
    }

    /*
    if (HdChangeTracker::IsCullStyleDirty(*dirtyBits, id)) {
        _cullStyle = GetCullStyle(sceneDelegate);
    }
    */

    if (HdChangeTracker::IsDoubleSidedDirty(*dirtyBits, id)) {
        _meshData.doubleSided = IsDoubleSided(sceneDelegate);
    }

    // It seems like you should only clear the "Scene" dirty bits because
    // there are other dirty bits we shouldn't process in Sync.
    // See HdStMesh::Sync
    *dirtyBits &= ~HdChangeTracker::AllSceneDirtyBits;
}

void
HydraPassthroughMesh::_PrepareNormalComputations(
            const SdfPath &id,
            const std::shared_ptr<HydraPassthroughResourceRegistry> &resourceRegistry,
            HdMeshReprDesc const &desc,
            HdDirtyBits *dirtyBits,
            bool *requireSmoothNormals,
            bool *requireFlatNormals)
{
    // In HdStMesh they loop over all reprdescs for the current repr to 
    // see if any require smooth or flat normals. We are not initializing
    // these reprs this way in hydra passthrough, so we will just check our
    // single desc. See HdStMesh::_UpdateRepr for relevant code.
    if (desc.geomStyle != HdMeshGeomStyleInvalid) {
        if (desc.flatShadingEnabled) {
            *requireFlatNormals = true;
        } else {
            *requireSmoothNormals = true;
        }
    }

    // If it's impossible for this mesh to use smooth normals, we can clear
    // the dirty bit without computing them.  This is ok because the
    // conditions that are checked (topology, display style) will forward their
    // invalidation to smooth normals in PropagateDirtyBits.
    if (!_topology.CanUseSmoothNormals()) {
        *requireSmoothNormals = false;
    }

    // If the subdivision scheme can use triangle normals,
    // disable flat normal generation.
    if (_topology.CanUseTriangulatedFlatNormals()) {
        *requireFlatNormals = false;
    }

    // If we're refining, we can only do smooth normals, so ignore flat
    // normal requests.
    if (_topology.GetRefineLevel() > 0) {
        *requireFlatNormals = false;
    }

    // If we want smooth normals but there are no faces, we don't need normals
    if (*requireSmoothNormals && _topology.GetNumFaces() == 0) {
        *requireSmoothNormals = false;
    }

    if (*requireSmoothNormals && !_vertexAdjacencyBuilder) {
        _PopulateAdjacency(resourceRegistry);
    }

    if (HdChangeTracker::IsPrimvarDirty(*dirtyBits, id, HdTokens->normals)) {
        _sceneNormals = false;
    }
}

void
HydraPassthroughMesh::_PopulateAdjacency(
    const std::shared_ptr<HydraPassthroughResourceRegistry> &resourceRegistry)
{
    HD_TRACE_FUNCTION();
    HF_MALLOC_TAG_FUNCTION();

    // ask registry if there's a sharable vertex adjacency
    auto vertexAdjacencyBuilderInstance =
            resourceRegistry->RegisterVertexAdjacencyBuilder(_topologyId);

    if (vertexAdjacencyBuilderInstance.IsFirstInstance()) {
         auto vertexAdjacencyBuilder =
             std::make_shared<HydraPassthroughVertexAdjacencyBuilder>();

        // create adjacency table for smooth normals
        HdBufferSourceSharedPtr vertexAdjacencyComputation =
            vertexAdjacencyBuilder->
                GetSharedVertexAdjacencyBuilderComputation(&_topology);
        resourceRegistry->AddGenericSource(GetId(), vertexAdjacencyComputation);

        // also set up a Vt buffer source to pull the data
        HdBufferSourceSharedPtr vertexAdjacencyBufferSource =
            vertexAdjacencyBuilder->GetVertexAdjacencyBufferSource();
        resourceRegistry->AddGenericSource(GetId(), vertexAdjacencyBufferSource);

        vertexAdjacencyBuilderInstance.SetValue(vertexAdjacencyBuilder);
    }
    _vertexAdjacencyBuilder = vertexAdjacencyBuilderInstance.GetValue();
}

void
HydraPassthroughMesh::_UpdateTopologyDependentComputations(
    HdSceneDelegate *sceneDelegate,
    const std::shared_ptr<HydraPassthroughResourceRegistry> &resourceRegistry,
    HdMeshReprDesc const &desc,
    HdReprSharedPtr &repr,
    HdDirtyBits     *dirtyBits
    )
{
    // If refined, we submit a subdivision preprocessing no matter what desc says
    if (_topology.GetRefineLevel() > 0) {
        // OpenSubdiv preprocessing
        HdBufferSourceSharedPtr
            topologySource = _topology.GetOsdTopologyComputation(GetId());
        resourceRegistry->AddGenericSource(GetId(), topologySource);
    }

    const auto &id = GetId();
    const bool doQuadrangulate = MeshUtil::UseQuadIndices(
                                                sceneDelegate->GetRenderIndex(),
                                                sceneDelegate->GetMaterialId(id),
                                                &_topology);

    // We also need quadinfo if requested.
    // Note that this is needed even if refineLevel > 0, in case
    // HdMeshGeomStyleHull is going to be used.
    //
    // See HdStMesh::_UseQuadIndices
    if (doQuadrangulate) {
        // Quadrangulate preprocessing
        HdBufferSourceSharedPtr quadInfoBuilder =
            _topology.GetQuadInfoBuilderComputation(id);
        resourceRegistry->AddGenericSource(id, quadInfoBuilder);
    }

    // Record geom subsets for the output data. Unlike HdSt, which builds a
    // separate draw item and index buffer per subset, we build the single
    // index buffer below regardless of subsets. Our primitiveParam always
    // decodes to the authored coarse face (for the triangulated,
    // quadrangulated, and refined paths alike), so packaging can map fine
    // primitives back to subsets when building per-material draw groups.
    //
    // Subset changes, including material rebinds on the subset prim, reach
    // us as DirtyTopology (see HdSceneIndexAdapterSceneDelegate, which marks
    // the parent rprim's topology dirty for any dirtied geomSubset prim), so
    // refreshing here keeps these current. The points geom style draws the
    // coarse points and ignores subsets, as HdSt does.
    _meshData.geomSubsets.clear();
    if (desc.geomStyle != HdMeshGeomStylePoints) {
        for (const HdGeomSubset &geomSubset : _topology.GetGeomSubsets()) {
            _meshData.geomSubsets.push_back(
                {geomSubset.id, geomSubset.materialId, geomSubset.indices});
        }
    }

    // Create index buffer source for the current representation.
    {
        HdBufferSourceSharedPtrVector sources;
        HdBufferSourceSharedPtr source;

        if (desc.geomStyle == HdMeshGeomStylePoints) {
            // create coarse point indices
            source = _topology.GetPointsIndexBuilderComputation();
            sources.push_back(source);
        } else if (_topology.GetRefineLevel() > 0) {
            // description can also affect refine level if it indicates we're
            // rendering a hull. We may need to take that into account if we
            // support it. See HdStMesh::_GetRefineLevelForDesc

            // create refined indices, primitiveParam and edgeIndices
            source = _topology.GetOsdIndexBuilderComputation();
            sources.push_back(source);

            // Add computations for face varying primvar indices
            if (_topology.GetSubdivTags().GetFaceVaryingInterpolationRule() !=
                    PxOsdOpenSubdivTokens->all) {
                for (size_t i = 0;
                        i < _fvarTopologyTracker.GetNumTopologies();
                        ++i) {
                    HdBufferSourceSharedPtr fvarIndicesSource =
                        _topology.GetOsdFvarIndexBuilderComputation(i);
                    sources.push_back(fvarIndicesSource);
                }
            }
        } else if (doQuadrangulate) {
            // not refined = quadrangulate
            // create quad indices, primitiveParam and edgeIndices
            source = _topology.GetQuadIndexBuilderComputation(id);
            sources.push_back(source);
        } else {
            // create triangle indices, primitiveParam and edgeIndices
            source = _topology.GetTriangleIndexBuilderComputation(id);
            sources.push_back(source);
        }

        resourceRegistry->AddIndexSources(id, std::move(sources));
    }

    _UpdatePrimvarComputations(
        sceneDelegate, resourceRegistry, desc, repr, dirtyBits);
}

void
HydraPassthroughMesh::_UpdatePrimvarComputations(
    HdSceneDelegate *sceneDelegate,
    const std::shared_ptr<HydraPassthroughResourceRegistry> &resourceRegistry,
    HdMeshReprDesc const &desc,
    HdReprSharedPtr &repr,
    HdDirtyBits     *dirtyBits
    )
{
    const SdfPath &id = GetId();

    // Now populate primvar sources and computations that we need.

    // prepare for normal computations
    bool requireSmoothNormals = false;
    bool requireFlatNormals =  false;
    _PrepareNormalComputations(
            id,
            resourceRegistry,
            desc,
            dirtyBits,
            &requireSmoothNormals,
            &requireFlatNormals);

    // Get the only draw item we created
    HdDrawItem *drawItem = repr->GetDrawItem(0);

    /* CONSTANT PRIMVARS, TRANSFORM, EXTENT AND PRIMID */
    if (HdChangeTracker::IsAnyPrimvarDirty(*dirtyBits, id) ||
        HdChangeTracker::IsTransformDirty(*dirtyBits, id) ||
        HdChangeTracker::IsExtentDirty(*dirtyBits, id) ||
        HdChangeTracker::IsPrimIdDirty(*dirtyBits, id)) {

        HdPrimvarDescriptorVector constantPrimvars =
            MeshUtil::GetMeshPrimvarDescriptors(
                    this, sceneDelegate, HdInterpolationConstant, &_topology);
        
        // XXX we need this draw item to get bounds
        bool hasMirroredTransform = _hasMirroredTransform;
        PrimUtil::PopulateConstantPrimvars(this,
                                     &_sharedData,
                                     sceneDelegate,
                                     resourceRegistry.get(),
                                     drawItem,
                                     dirtyBits,
                                     constantPrimvars,
                                     &hasMirroredTransform);

        _hasMirroredTransform = hasMirroredTransform;
        
        // Check if normals are provided as a constant primvar
        for (const HdPrimvarDescriptor& pv : constantPrimvars) {
            if (pv.name == HdTokens->normals) {
                _sceneNormalsInterpolation = HdInterpolationConstant;
                _sceneNormals = true;
            }
        }

        // Also want to check existence (not value) of displayOpacity primvar
        _displayOpacity = _displayOpacity || 
            !sceneDelegate->Get(id, HdTokens->displayOpacity).IsEmpty();
    }

    /* VERTEX AND VARYING PRIMVARS */
    if ((*dirtyBits & HdChangeTracker::NewRepr) ||
        HdChangeTracker::IsAnyPrimvarDirty(*dirtyBits, id)) {
        MeshUtil::PopulateVertexAndVaryingPrimvars(
                this, id, sceneDelegate, resourceRegistry.get(), &_topology,
                _vertexAdjacencyBuilder.get(), desc, drawItem,
                dirtyBits, requireSmoothNormals);
    }

    /* FACEVARYING PRIMVARS */
    if (HdChangeTracker::IsAnyPrimvarDirty(*dirtyBits, id)) {
        MeshUtil::PopulateFaceVaryingPrimvars(
                this, id, sceneDelegate, resourceRegistry.get(), &_topology,
                &_fvarTopologyTracker,
                drawItem, dirtyBits);
    }

    /* ELEMENT PRIMVARS */
    if (requireFlatNormals ||
        HdChangeTracker::IsAnyPrimvarDirty(*dirtyBits, id)) {
        MeshUtil::PopulateElementPrimvars(
                this, id, sceneDelegate, resourceRegistry.get(), &_topology,
                drawItem, dirtyBits,
                requireFlatNormals);
    }
}

PXR_NAMESPACE_CLOSE_SCOPE
