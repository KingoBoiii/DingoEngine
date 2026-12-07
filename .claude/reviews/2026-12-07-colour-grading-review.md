# Colour grading review (branch `feat/colour-grading`)

Two fresh reviewers with no context from the work, run in parallel:
- **Milestone** (engine-reviewer, Opus, effort high): `git diff 0e4d9bd6...HEAD` (Phases 1, 2a, 2b) plus Phase 3's `ToneMap` GPU timer in `PostProcess.cpp`. Per-phase findings were already fixed in each phase (plan "As built"), so this pass looked at cross-phase interactions: pass order and the neutral bit-identity, LUT lifetime and hot reload, pipeline rebuilds, RGBA16F everywhere, scene-file fields and size asserts, the new timer, `///` coverage and docs against headers.
- **Dustlight** (fresh-reviewer, Sonnet, effort medium): Phase 3's working tree: the *Grade* panel, `GradePresets`, `--grade=`/`--grade-lut`, the `--check` grade stages, `ember.cube` and its generator, README, licences and docs.

Counts: **High 0, Medium 1, Low 12.** All fixed or documented; L5 fixed by #393.

## Fix status

| # | Finding | Status |
|---|---|---|
| L1 | `docs/post-processing.md` said a LUT is saved only as `res:`; an `AssetManager` LUT is saved as `asset:<path>` | Fixed in the doc |
| L2 | The new `ToneMap` timer wasn't documented | Fixed: costs section of `docs/post-processing.md` |
| L3 | `ToneMap` adds one more query toward the 32-a-frame cap; two full HDR views plus the overlays reach about 30 | Documented in `docs/post-processing.md` costs |
| L4 | Loading a `res:` name that resolves to a 3D texture into a 2D texture field (sprite, material) was accepted; saving and `asset:` already refused it. A hand-edited file could bind a 3D texture to a `texture2D` slot | Fixed: the `res:` branch of `SceneSerializer.cpp` loads it as null with a warning; regression check in ColourGrading Test |
| L5 | `.cube` assets are parsed on the main thread (no `Decode` step), so `LoadAsync` and hot reload of a 64³ cube hitch | Fixed (#393): `Decode` on the loader thread, `Publish` on the main thread |
| D-M1 | `--check`'s restore stage rebuilt the launch grade without `--grade-lut`, and verified against the same thing, so it passed by construction | Fixed: `MakeLaunchGrade` used by start-up and the restore stage, compared with `SameGrade` |
| D-L1 | Ember/warm/cool/faded thresholds never run on a GPU | Run on 3 backends; logged deltas in the plan's As built |
| D-L2 | Grade stages leave camera preset 1, environment 0 and sun time 15 set | Kept: they are the last check group, as the auto exposure stages before them leave preset 1 |
| D-L3 | `--grade=off --grade-lut` showed "Off" with an inactive LUT | Fixed: `--grade-lut` turns the grade on; README says so |
| D-L4 | With no LUT loaded, `--grade=ember` runs a neutral grade | Kept: the load warns, the combo disables Ember and `--check` fails its stage |
| D-L5 | Scene keeps the LUT pointer until teardown | Checked: the scene is destroyed in `OnDetach` before the `AssetManager` shuts down |
| D-L6 | A comment in `GradePresets.h` restated the code | Fixed: removed |
| D-L7 | README said "the switch" for the *Grade* checkbox | Fixed |

Checked with no finding: pass order exposure → grade → curve → LUT → dither, per-step neutral skip (bit-identical neutral grade); `ColourGradeUniform` std140 layout; LUT slot keyed on `GetId`, reset before each draw, never deleted by the chain; hot reload keeps the id and bumps the generation; `BindTexture` compares format and dimension, so LUT swaps don't accumulate pipelines; clamp-to-edge linear sampler; size asserts 72/200/208 and complete `Fields<>` rows; every LUT RGBA16F with one mip; `///` on every new public declaration, no vendor types in headers; `scripts/check-layers.py` passes; the `ToneMap` timer nests in `Post`, covers all three draw branches with no early return; flag parsing; LUT ownership in Dustlight; line endings.
