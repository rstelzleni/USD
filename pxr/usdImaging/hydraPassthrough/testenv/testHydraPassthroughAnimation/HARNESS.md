# Animation test harness (stages 0-2)

Status: draft for review, 2026-12-03. Once approved, everything marked
**frozen** below is locked: implementation agents may read it but not
change it. Changes to frozen files go through the user.

This harness checks the implementation of stages 0-2 of
`docs/animation-plan.md` (usd-graphql-foundation repo). It is
deliberately independent of the implementation's internal design: it
talks to the implementation through a small adapter, and takes its
expected values from USD APIs or from a single-frame render that takes
a different code path from the one under test.

## Layout

    testenv/testHydraPassthroughAnimation/
      HARNESS.md                 this file                         frozen
      genAnimationAssets.py      asset generator                   frozen
      assets/                    generated assets (committed)      frozen
      baseline/                  pre-change base-render digests    frozen
      oracle.py                  expected values from USD APIs     frozen
      checks.py                  the checks below                  frozen
      adapter.py                 implementation-facing adapter     editable
    testenv/testHydraPassthroughAnimation.py   ctest entry point   frozen

`adapter.py` is the only file implementation agents edit. It is small
and every change to it is called out in the stage PR. Any change to it
that alters a comparison (rather than how data is obtained) is a frozen
change in disguise and is not allowed.

Frozen files are enforced with Claude Code permission deny rules on
`Edit`/`Write` for these paths in the experiment tree, plus a checksum
file the orchestrator verifies before each stage gate.

## External assets

Not committed (licence). Used when present, skipped with a visible
"SKIPPED (env var not set)" line otherwise:

- `HDPT_ANIM_PIXAR_SKEL_DIR` → the `UsdSkelExamples` directory.
  Uses `HumanFemale/HumanFemale.walk.usd` and
  `HumanFemale/HumanFemale.keepAlive.usd`.
- `HDPT_ANIM_EXTRA_ASSETS` → colon-separated list of extra `.usd*`
  files, run through the generic checks only (I1, I3-completeness, I4,
  I6). `example.usda` from python-for-prim-properties goes here.

External assets get the generic checks with their own authored range,
requested at stride 1, at stride 4, and as two halves.

In the experiment container these live at `/data/pixar/UsdSkelExamples`
and `/data/external/example.usda`.

## Adapter contract

The adapter exposes the implementation in a normalized form so the
checks do not depend on wire-format decisions (TRS vs matrices, track
container types, property naming details inside the C++ code).

    adapter.render_base(stage, settings) -> Snapshot
    adapter.render_frame(stage, time, settings) -> Snapshot
        # stage 0: Render(stage, timeCode), full sync at that time
    adapter.render_animation(stage, start, end, stride, settings)
        -> (Snapshot base, list[Track])
        # stage 1-2: base render + tracks from one manager
    adapter.mapping_hash(snapshot, objectId) -> str
        # stage 2: corner-to-vertex mapping / topology hash

    Snapshot: objectId -> {property -> value}
      objectId   the authored USD prim path of the object (for meshes
                 drawn through native instancing: the prototype mesh
                 path plus the instance origin, see I2-native)
      property   track property names from the plan: transform,
                 visibility, points, normals, instanceTransforms,
                 instanceIndices, primvars:<name>, focalLength, ...,
                 intensity, color, params:<input>
      value      plain Python: matrices as Gf.Matrix4d, arrays as lists
                 of tuples, in the *extracted* (welded/deindexed) vertex
                 order the client would receive

    Track: objectId, property, frames (list[float]),
           values (list, one per frame, same value form as Snapshot),
           interpolation ('step' | 'linear')

Matrix-valued tracks are handed to the checks as `Gf.Matrix4d` per
frame regardless of the wire encoding. If the wire format is TRS, the
adapter recomposes. The harness supplies its own reference
interpolator (`checks.interpolate`): step, linear for vectors and
scalars, and TRS (lerp translation/scale, slerp rotation) for matrices.

## Tolerances

- Matrices: 1e-4 absolute per element (as existing tests).
- Float vectors/scalars: 1e-5 relative, 1e-6 absolute floor.
- Integer arrays, booleans, tokens: exact.
- Interpolated mid-frame checks (I8): 1e-3 relative on positions.

## Checks

Each check is named; `knownLimitation` assets can list check names in
`limitationChecks` to have them reported as XFAIL instead of failing.
An unexpected pass of a listed limitation is reported (not failed) so
the list can be pruned.

**I0 — Stage 0 hygiene.**
- Rendering the same stage N=50 times with one manager leaves the
  manager's task count and each mesh's draw-item count unchanged after
  the first render. Observed through a debug accessor the adapter
  exposes (`adapter.debug_counts(manager)`); the implementation decides
  how to expose it.
- After `Cleanup()`, the caller's Python stage and prims are still
  valid (regression test for the stage-expiry bug).

**I1 — Track application equals a full render (master check).**
For every asset, every request, every frame f in the request:
`apply(base, tracks, f) == render_frame(stage, f)` for every object
and every property present in `render_frame`. `apply` evaluates each
track at f with the harness interpolator; f is always a sample frame
here, so interpolation mode does not matter yet. Properties without a
track keep their base value.

This is the check most bugs will hit. `render_frame` is a fresh full
sync at time f in a new manager, which is a different code path from
the incremental `SetTime` loop.

**I2 — USD API oracle.**
Independent of hydraPassthrough entirely; `oracle.py` computes:
- transform: `UsdGeomXformCache(f).GetLocalToWorldTransform(prim)`.
- visibility: `UsdGeomImageable.ComputeVisibility(f)`.
- instanceTransforms: `PointInstancer.ComputeInstanceTransformsAtTime`
  composed with the instancer's local-to-world (the existing
  instancing-test convention), compared order-insensitively by
  instance index.
- native instancing (I2-native): per instance origin path, world
  transform of the prototype mesh composed with the instance's
  world transform.
- focalLength, intensity, color, displayColor (constant/uniform),
  params:diffuseColor: `attr.Get(f)` (evaluates splines and clips).
- skel_simple points: `UsdSkel.Cache` + `SkinningQuery.ComputeSkinnedPoints`
  at f, compared after mapping through the base mesh's extraction
  (order-insensitive per extracted vertex position set if no mapping
  is exposed).
Applied at every frame of every request, to the tracks evaluated at f
(not to render_frame), and to the base at the canonical time.

**I3 — Minimality and completeness.**
- Every `expectTracks` entry has a track over the full-range request.
- No `expectNoTracks` entry has a track in any request.
- Static asset: zero tracks in every request.
- Completeness for external assets: any property whose I1 value
  differs from the base at some frame has a track.

**I4 — Range composition.**
For requests [a,b] and [c,d] that tile a larger request [a,d]
(the generator's requests include such splits), evaluating the union
of the two responses at every frame equals evaluating [a,d]. Each
response includes its endpoint frames.

**I5 — Dedupe rule.**
- A track may be absent only if its value equals the base value at
  every frame of the request (checked as part of I1).
- A track that is constant within the request but differs from the
  base is present with ≥1 sample (`constant_in_range`, request [5,10]).
- `FlatSamples` and the flat spline produce no track.

**I6 — Determinism.**
- `render_base` twice (separate managers) → identical snapshots,
  identical mapping hashes for every mesh.
- The base returned alongside every request of an asset has identical
  mapping hashes (range never affects the base).
- Meshes with points/normals tracks are not welded: their extracted
  vertex count equals the deindexed count. Meshes without vertex
  tracks weld exactly as before (I7).

**I7 — Canonical time and baseline.**
- Base equals `render_frame(stage, startTimeCode)` when authored,
  else `render_frame(stage, EarliestTime)`.
- For assets whose canonical time gives the same values as the
  pre-change behaviour (all except `canonical_late_start`), the base
  snapshot digest equals the digest in `baseline/`, captured from
  build `6db79e320` (pre-change `Render()` +
  `ExtractWeldedRenderDataCopy()`) before any implementation work.
  Also applied to the existing hydraPassthrough test scenes.

**I8 — Interpolation between samples.**
For stride > 1 requests, evaluate tracks with the harness interpolator
at the skipped frames and compare with `render_frame`. Expected to
hold for slowly varying data at stride ≤ 4. `rotation_past_360` at
stride 16 is a declared limitation (`interpolatedMidFrames@stride16`).
Step-interpolated properties (visibility) must match exactly.

**I9 — Unsupported cases are explicit.**
- `topology_change`: a warning is emitted (captured via
  `Tf.Diagnostic` delegate / stderr) exactly once per mesh, first-frame
  topology is held, and no points track changes length.
- `point_instancer_invisibleIds`: either I1/I2 pass (supported), or
  the implementation emits a warning and the asset is moved to a
  documented limitation by the user. Agents may not make that move.

**I10 — Performance guard (report only).**
Wall time and peak RSS per asset for base, full-range animation and
N separate `render_frame` calls. Reported, not failed. Records the
incremental-loop speedup the plan relies on, and the cost of the
HumanFemale walk.

## Asset cases

Generated by `genAnimationAssets.py`; each file carries its own
`animTest` metadata (description, requests, expected/forbidden tracks,
render settings, limitations).

| Asset | Exercises |
|---|---|
| static | zero tracks; baseline identity |
| canonical_default_and_samples | default + samples; samples win at startTimeCode |
| canonical_late_start | startTimeCode after first sample |
| canonical_no_start | no range authored → EarliestTime |
| xform_hierarchy | inherited animation; static sibling gets nothing |
| rotation_past_360 | sample-frame exactness; TRS limitation at stride 16 |
| sparse_samples | sparse/fractional samples, out-of-range requests |
| constant_in_range | dedupe rule both ways |
| visibility | mesh and inherited visibility, step |
| primvars_displayColor | 4 interpolations through the vertex mapping |
| camera | transform + focalLength; static focusDistance |
| lights | intensity/color/transform; static light |
| material | params:diffuseColor; static roughness |
| point_instancer | animated positions/orientations |
| point_instancer_invisibleIds | varying instance count (open question) |
| native_instancing | prototype-internal + per-instance animation |
| vertex_anim | points/normals tracks; welding exclusion |
| subdiv_vertex_anim | refined points per frame (refineLevel 1) |
| topology_change | warn + hold |
| splines | bezier/held/linear+loop; flat spline dedupes |
| value_clips | clip-driven animation across a clip switch |
| skel_simple | CPU-skinned points (committed skel stand-in) |
| HumanFemale walk / keepAlive (external) | real-world skel at scale |
| example.usda (external) | Euler rotation samples |

## Decisions needed from the user before freezing

1. objectId convention: authored prim path (proposed) vs Hydra id.
2. Whether `debug_counts` (I0) may add a debug-only accessor to the
   C++ API, or should use perf counters only.
3. I8 tolerance and the stride ≤ 4 expectation.
4. Whether I10 should fail on a regression threshold later.
