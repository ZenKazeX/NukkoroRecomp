# landdisp inventory: every guest function of area 04 -> native

Rows: `distance-streaming-re\04-land-display-culling-camera\functions.tsv` (the area's whole scope, including the
far / near writers of areas 05 / 06 whose call sites area 04 documents). Native functions are in
`runtime/include/landdisp/` (namespace `landdisp`); "oracle" names the suite of `runtime/tests/landdisp_tests.cpp`
that compares the native function with the original instructions (README.md "Proofs"). Generator:
`.build\ds-scratch\gen_inventory.py` (untracked).

Counts: NOT DONE 95, PROVEN 30, REPLACED-BY-DESIGN 3 (total 128).
No row is NATIVE-UNPROVEN: every native function of this piece has its oracle.

| address | name (RE record) | status | native | reason / proof |
|---|---|---|---|---|
| 0x800460C0 | LandDisp_CreateAll (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x8004604C | LandDisp_KillAll (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x8004625C | LandDispManager::ctor (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x80045FDC | LandDispManager::dtor (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x800477A0 | LandDispManager::dtor thunk (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x8004620C | LandDispManager::Exec (inv) | PROVEN | land_disp_exec | oracle: suite layer draw (exec variant) |
| 0x800471BC | LandDrawLayer (inv) | PROVEN | land_draw_layer | oracle: suite layer draw |
| 0x80046D80 | LandLayerStates (inv) | PROVEN | layer_states (+ recipe_for as data) | oracle: suite layer states |
| 0x800461A0 | RenderLevelRoot_Get (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x80046194 | RenderLevel_At (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x801E4B0C | RenderLevelRoot::ctor (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x801E4AB0 | RenderLevelRoot::dtor (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x80046CEC | LandCreateLayerWorlds (inv) | NOT DONE | - | RpWorldCreate x15 (RpWorldCreate 0x80461188 is not ported in rwcore yet) |
| 0x800474DC | LandManager::dtor (inv) | NOT DONE | - | land manager dtor / RG1 member callback: owned by the landstream piece (area 03); the callback's env-map step 0x80038148 is PROVEN here |
| 0x80046438 | LandLayerWorldLoaded (inv) | NOT DONE | - | land manager dtor / RG1 member callback: owned by the landstream piece (area 03); the callback's env-map step 0x80038148 is PROVEN here |
| 0x80038148 | LandEnvMapScale (inv) | PROVEN | land_env_map_scale | oracle: suite env map |
| 0x80038184 | ClumpEnvMapScale (inv) | PROVEN | clump_env_map_scale | oracle: suite env map |
| 0x800390A0 | MaterialEnvMapScale (inv) | PROVEN | material_env_map_scale / env_map_clamp | oracle: suite env map |
| 0x80039058 | AtomicEnvMapScale (inv) | PROVEN | atomic_env_map_scale | oracle: suite env map |
| 0x804616BC | RpWorldForAllMaterials (RW, name INFERRED) | PROVEN | world_for_all_materials | oracle: suite env map (inside 0x80038148) |
| 0x80013BC4 | TextureChangeMgr_Get (inv) | NOT DONE | - (host: flipbook_frame) | texture-change set creation at load: heap and task-tree allocations (gameplay-visible heap); not in this round |
| 0x8004FEE0 | TextureChangeMgr_AddADB (inv) | NOT DONE | - (host: flipbook_frame) | texture-change set creation at load: heap and task-tree allocations (gameplay-visible heap); not in this round |
| 0x8004FBD0 | TextureChange_RegisterWorld (inv) | NOT DONE | - (host: flipbook_frame) | texture-change set creation at load: heap and task-tree allocations (gameplay-visible heap); not in this round |
| 0x8004FC8C | TextureChange_MatchMaterial (inv) | NOT DONE | - (host: flipbook_frame) | texture-change set creation at load: heap and task-tree allocations (gameplay-visible heap); not in this round |
| 0x8004F988 | TextureChange_MakeSet (inv) | NOT DONE | - (host: flipbook_frame) | texture-change set creation at load: heap and task-tree allocations (gameplay-visible heap); not in this round |
| 0x8004F6D0 | TextureChange_NewSet (inv) | NOT DONE | - (host: flipbook_frame) | texture-change set creation at load: heap and task-tree allocations (gameplay-visible heap); not in this round |
| 0x8004F4A8 | TTextureChange::ctor (inv) | NOT DONE | - (host: flipbook_frame) | texture-change set creation at load: heap and task-tree allocations (gameplay-visible heap); not in this round |
| 0x8004F284 | TTextureChange::Init (inv) | NOT DONE | - (host: flipbook_frame) | texture-change set creation at load: heap and task-tree allocations (gameplay-visible heap); not in this round |
| 0x8004F3C4 | TTextureChange::Exec (inv) | PROVEN | texture_change_exec | oracle: suite texture change |
| 0x8004F1C4 | TTextureChange::ApplyEntry (inv) | PROVEN | texture_change_apply | oracle: suite texture change |
| 0x8004F0FC | TTextureChange::FrameAt (inv) | PROVEN | texture_change_frame_at (+ flipbook_local_time / flipbook_key) | oracle: suite texture change |
| 0x8004F420 | TTextureChange::dtor (inv) | NOT DONE | - (host: flipbook_frame) | texture-change set creation at load: heap and task-tree allocations (gameplay-visible heap); not in this round |
| 0x800289B0 | LightManager_Get (inv) | NOT DONE | - | light manager (shared with every object draw); called through the seam |
| 0x80047E24 | LightManager_AttachWorld (inv) | NOT DONE | - | light manager (shared with every object draw); called through the seam |
| 0x80047E98 | LightManager_Detach (inv) | NOT DONE | - | light manager (shared with every object draw); called through the seam |
| 0x80047EF0 | LightManager_AttachOne (inv) | NOT DONE | - | light manager (shared with every object draw); called through the seam |
| 0x800477A8 | LightManager_ApplyGroup (inv) | NOT DONE | - | light manager (shared with every object draw); called through the seam |
| 0x80498F74 | RwGcn_SetAlphaCompare (inv) | REPLACED-BY-DESIGN | - (host: LayerRecipe alpha_compare / z_comp_loc) | GX state cache of the GC driver; the guest calls stay (seam); the host reads the recipe as data |
| 0x804987C8 | RwGcn_SetZCompLoc (inv) | REPLACED-BY-DESIGN | - (host: LayerRecipe alpha_compare / z_comp_loc) | GX state cache of the GC driver; the guest calls stay (seam); the host reads the recipe as data |
| 0x801D03C0 | RenderStart::ctor (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x801D032C | RenderStart::Exec (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x801D02DC | RenderStop::ctor (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x801D0250 | RenderStop::Exec (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x801D01D8 | CameraMatrix::ctor (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x801D019C | CameraMatrix::Exec (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x801D058C | CameraRender::ctor (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x801D04D4 | CameraRender::Exec (inv) | PROVEN | camera_render_exec | oracle: suite camera render |
| 0x801D0554 | CameraRender_States (inv) | PROVEN | camera_render_states | oracle: suite camera render |
| 0x801D046C | CameraRenderClose::ctor (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x801D0418 | CameraRenderClose::Exec (inv) | PROVEN | camera_render_close_exec | oracle: suite camera render |
| 0x801E5130 | RenderAttach_Start::ctor (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x801E5100 | RenderAttach_Start::Exec (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x801E506C | RenderAttach_Div::ctor (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x801E4EF0 | RenderAttach_Div::Exec (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x801E4EA8 | RenderAttach_Static::ctor (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x801E4E40 | RenderAttach_Static::Exec (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x801E50B8 | RenderAttach_End::ctor (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x801E50B4 | RenderAttach_End::Exec (inv) | NOT DONE | - (order as data: FrameStep, frame_step_of_layer) | task-tree construction / attach plumbing: the task order is guest behaviour (2P double run, TFogSet position) and stays translated |
| 0x8000DCC0 | CameraManager_Get (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x80272598 | CameraManager::ctor (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x80271BB4 | CameraManager_CreateCamera (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x8027245C | CameraManager::dtor (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x80272FA8 | CameraManager_DefaultViewWindow (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x80271E5C | Camera_Set2D (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x80271D50 | Camera_Reset2D (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x80271F9C | Camera_PushViewport (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x8027211C | Camera_SelectViewport (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x80272178 | Camera_SetViewportMode (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x80272180 | Camera_ViewportId (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x802732B4 | Viewport_IdFor (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x802732A0 | Viewport_Rect (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x802731A4 | Viewport_Fraction (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x80272FF0 | Camera_SetRasters (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x8000F860 | ViewWindowFromFov (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x80271F4C | ViewWindowEqual (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x801C28A8 | GameCamera_Fov (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x80272608 | viewport vector init (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x80272638 | viewport vector helper (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x80272668 | viewport vector helper (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x802726A8 | viewport vector helper (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x802726D8 | viewport vector helper (inv) | NOT DONE | - | camera manager / viewport plumbing; read by the native renderer's canonical camera (System); 0x80271F9C is a lift site. Not in this round |
| 0x802BECB0 | NowLoadingCamera::ctor (inv) | NOT DONE | - | NowLoading / boot 2D cameras: RW defaults, no world (presentation, REWRITE SPEC (b)) |
| 0x802BE9D4 | NowLoadingCamera::Exec (inv) | NOT DONE | - | NowLoading / boot 2D cameras: RW defaults, no world (presentation, REWRITE SPEC (b)) |
| 0x802BEBD0 | NowLoadingCamera::dtor (inv) | NOT DONE | - | NowLoading / boot 2D cameras: RW defaults, no world (presentation, REWRITE SPEC (b)) |
| 0x80306B48 | BootScreen_Setup (inv) | NOT DONE | - | NowLoading / boot 2D cameras: RW defaults, no world (presentation, REWRITE SPEC (b)) |
| 0x80306D80 | BootScreen_Loop (inv) | NOT DONE | - | NowLoading / boot 2D cameras: RW defaults, no world (presentation, REWRITE SPEC (b)) |
| 0x8016AD3C | TFogSet::ctor (area 05) | NOT DONE | - | far / near writer owned by area 05 (fog piece) or 06 (stageload piece); the RwCamera setters it calls are PROVEN here |
| 0x8016A904 | TFogSet::Exec (area 05) | NOT DONE | - | far / near writer owned by area 05 (fog piece) or 06 (stageload piece); the RwCamera setters it calls are PROVEN here |
| 0x80174500 | EventStart (area 06) | NOT DONE | - | far / near writer owned by area 05 (fog piece) or 06 (stageload piece); the RwCamera setters it calls are PROVEN here |
| 0x80174480 | EventEnd (area 06) | NOT DONE | - | far / near writer owned by area 05 (fog piece) or 06 (stageload piece); the RwCamera setters it calls are PROVEN here |
| 0x801740B8 | EventScriptCommand (area 06) | NOT DONE | - | far / near writer owned by area 05 (fog piece) or 06 (stageload piece); the RwCamera setters it calls are PROVEN here |
| 0x80486AA8 | RwCameraCreate (RW) | NOT DONE | - | RenderWare core camera / world plugin: proven native port in rwcore (native layout; rwcore_camera_tests, rewrite/rw-merged rpworld_camera_tests); in the running game 0x80485318 is owned by System::native_frustum_build. Not duplicated here |
| 0x804865A0 | RwCameraSetNearClipPlane (RW) | PROVEN | camera_set_near (+ camera_update_z) | oracle: suite camera setters |
| 0x8048665C | RwCameraSetFarClipPlane (RW) | PROVEN | camera_set_far (+ camera_update_z) | oracle: suite camera setters |
| 0x804869A0 | RwCameraSetViewWindow (RW) | PROVEN | camera_set_view_window | oracle: suite camera setters |
| 0x80486554 | RwCameraSetViewOffset (RW) | NOT DONE | - | RenderWare core camera / world plugin: proven native port in rwcore (native layout; rwcore_camera_tests, rewrite/rw-merged rpworld_camera_tests); in the running game 0x80485318 is owned by System::native_frustum_build. Not duplicated here |
| 0x8048689C | RwCameraSetProjection (RW) | NOT DONE | - | RenderWare core camera / world plugin: proven native port in rwcore (native layout; rwcore_camera_tests, rewrite/rw-merged rpworld_camera_tests); in the running game 0x80485318 is owned by System::native_frustum_build. Not duplicated here |
| 0x8048652C | RwCameraBeginUpdate (RW) | NOT DONE | - | RenderWare core camera / world plugin: proven native port in rwcore (native layout; rwcore_camera_tests, rewrite/rw-merged rpworld_camera_tests); in the running game 0x80485318 is owned by System::native_frustum_build. Not duplicated here |
| 0x80486504 | RwCameraEndUpdate (RW) | NOT DONE | - | RenderWare core camera / world plugin: proven native port in rwcore (native layout; rwcore_camera_tests, rewrite/rw-merged rpworld_camera_tests); in the running game 0x80485318 is owned by System::native_frustum_build. Not duplicated here |
| 0x80461C98 | WorldInitCameraExt (RW, name INFERRED) | NOT DONE | - | RenderWare core camera / world plugin: proven native port in rwcore (native layout; rwcore_camera_tests, rewrite/rw-merged rpworld_camera_tests); in the running game 0x80485318 is owned by System::native_frustum_build. Not duplicated here |
| 0x80461B6C | WorldCameraBeginUpdate (RW, name INFERRED) | PROVEN | world_camera_begin | oracle: suite world pass |
| 0x80461BB8 | WorldCameraEndUpdate (RW, name INFERRED) | PROVEN | world_camera_end | oracle: suite world pass |
| 0x80461BF4 | WorldCameraSync (RW) | PROVEN | world_camera_sync | oracle: suite world pass |
| 0x804863A4 | CameraBeginUpdate (RW orig, name INFERRED) | NOT DONE | - | RenderWare core camera / world plugin: proven native port in rwcore (native layout; rwcore_camera_tests, rewrite/rw-merged rpworld_camera_tests); in the running game 0x80485318 is owned by System::native_frustum_build. Not duplicated here |
| 0x80486340 | CameraEndUpdate (RW orig, name INFERRED) | NOT DONE | - | RenderWare core camera / world plugin: proven native port in rwcore (native layout; rwcore_camera_tests, rewrite/rw-merged rpworld_camera_tests); in the running game 0x80485318 is owned by System::native_frustum_build. Not duplicated here |
| 0x804862DC | CameraSync (RW orig, name INFERRED) | NOT DONE | - | RenderWare core camera / world plugin: proven native port in rwcore (native layout; rwcore_camera_tests, rewrite/rw-merged rpworld_camera_tests); in the running game 0x80485318 is owned by System::native_frustum_build. Not duplicated here |
| 0x80485318 | CameraBuildPerspClipPlanes (RW, name INFERRED) | NOT DONE | - | RenderWare core camera / world plugin: proven native port in rwcore (native layout; rwcore_camera_tests, rewrite/rw-merged rpworld_camera_tests); in the running game 0x80485318 is owned by System::native_frustum_build. Not duplicated here |
| 0x80485AFC | CameraBuildPerspViewMatrix (RW, name INFERRED) | NOT DONE | - | RenderWare core camera / world plugin: proven native port in rwcore (native layout; rwcore_camera_tests, rewrite/rw-merged rpworld_camera_tests); in the running game 0x80485318 is owned by System::native_frustum_build. Not duplicated here |
| 0x80486174 | CameraBuildParallelViewMatrix (RW, name INFERRED) | NOT DONE | - | RenderWare core camera / world plugin: proven native port in rwcore (native layout; rwcore_camera_tests, rewrite/rw-merged rpworld_camera_tests); in the running game 0x80485318 is owned by System::native_frustum_build. Not duplicated here |
| 0x80485C60 | CameraBuildParallelClipPlanes (RW) | NOT DONE | - | RenderWare core camera / world plugin: proven native port in rwcore (native layout; rwcore_camera_tests, rewrite/rw-merged rpworld_camera_tests); in the running game 0x80485318 is owned by System::native_frustum_build. Not duplicated here |
| 0x804844EC | RwBBoxCalculate (RW, name INFERRED) | NOT DONE | - | RenderWare core camera / world plugin: proven native port in rwcore (native layout; rwcore_camera_tests, rewrite/rw-merged rpworld_camera_tests); in the running game 0x80485318 is owned by System::native_frustum_build. Not duplicated here |
| 0x8048C3A4 | _rwFrameSyncDirty (RW, name INFERRED) | NOT DONE | - | RenderWare core camera / world plugin: proven native port in rwcore (native layout; rwcore_camera_tests, rewrite/rw-merged rpworld_camera_tests); in the running game 0x80485318 is owned by System::native_frustum_build. Not duplicated here |
| 0x80463180 | RpWorldAddCamera (RW) | PROVEN | world_add_camera | oracle: suite world pass |
| 0x804631D4 | RpWorldRemoveCamera (RW) | PROVEN | world_remove_camera | oracle: suite world pass |
| 0x80460FAC | RpWorldRender (RW) | PROVEN | world_render | oracle: suite world pass |
| 0x80463538 | CameraForAllSectorsInFrustum (RW, name INFERRED) | PROVEN | for_all_sectors_in_frustum(_guest) | oracle: suite world pass |
| 0x804626A8 | WorldSyncCamera (RW) | PROVEN | world_sync_camera | oracle: suites world sync + world pass |
| 0x804603E0 | SectorRenderAtomics (RW, name INFERRED) | PROVEN | sector_render_atomics | oracle: suite world pass |
| 0x80460318 | SectorRenderGeometry (RW, name INFERRED) | PROVEN | sector_render | oracle: suite world pass |
| 0x80460B60 | WorldSectorDefaultRender (RW, name INFERRED) | REPLACED-BY-DESIGN | - | GameCube sector pipeline (GX); the port's renderer draws sectors (pipeline_sector); rwcore's world sets renderCallBack NULL |
| 0x80461170 | RpWorldSetSectorRenderCallBack (RW, name INFERRED) | NOT DONE | - | RenderWare core camera / world plugin: proven native port in rwcore (native layout; rwcore_camera_tests, rewrite/rw-merged rpworld_camera_tests); in the running game 0x80485318 is owned by System::native_frustum_build. Not duplicated here |
| 0x80457720 | RpAtomicGetWorldBoundingSphere (RW) | PROVEN | atomic_world_sphere | oracle: suites sphere + world pass |
| 0x80487D40 | RwFrameDirty bits (RW, name INFERRED) | PROVEN | inside atomic_world_sphere (root private & 3) | oracle: suite sphere |
| 0x80486718 | RwCameraFrustumTestSphere (RW) | PROVEN | frustum_test_sphere | oracle: suites test sphere + world pass |
| 0x80039640 | TexDict_ForceFilter (inv) | NOT DONE | - | texture filter forcing (presentation; the host renderer's sampler choice) |
| 0x80039550 | Texture_ForceFilter (inv) | NOT DONE | - | texture filter forcing (presentation; the host renderer's sampler choice) |
| 0x80038B80 | TexDict_ForceFilter2 (inv) | NOT DONE | - | texture filter forcing (presentation; the host renderer's sampler choice) |
| 0x80038BB0 | Texture_ForceFilter2 (inv) | NOT DONE | - | texture filter forcing (presentation; the host renderer's sampler choice) |

## RenderWare leaves of area 04 reproduced inside the proven functions

Listed by area 04 as external leaves; the native functions above need them on guest memory, so they are written
here (guest layout) and proven through their callers. Their native-layout ports are rwcore's.

| address | name | native | proof |
|---|---|---|---|
| 0x8048827C | RwFrameUpdateObjects (RW, leaf of 04) | frame_update_objects | oracle: suites world pass + camera setters (inside 0x80463180 / the setters) |
| 0x804882E8 | RwFrameGetLTM (RW, leaf of 04) | frame_get_ltm (the hierarchy sync 0x8048C628 stays a guest call) | oracle: suites world sync + sphere |
| 0x80483390 | _rwSqrt (RW, leaf of 04) | rw_sqrt | oracle: suite sphere (real tables from _rwVectorOpen) |
| 0x804834A8 | RwV3dTransformPoint (RW, leaf of 04) | inside atomic_world_sphere | oracle: suite sphere |
