# setobj inventory: every guest function of area 01 -> native

Source of the list: `distance-streaming-re-set-objects-rangesunctions.tsv` (131 functions). Status:
- PROVEN: a native owner, equal to the original words in `setobj_contract_tests` (the case named after it);
- NATIVE-UNPROVEN: native, no oracle (none here);
- REPLACED-BY-DESIGN: its effect is served inside another owner; the function itself is not needed by this piece;
- NOT DONE: kept guest, with the reason.

Owned here = `NativeSetManager` (runtime/src/gekko/native_set_manager.cpp). None is installed (README section 5).

| address | name (RE record) | status | native | note |
|---|---|---|---|---|
| 0x80009548 | inv:CameraList_Get | NOT DONE | - | area 04 (camera list). The owners read the list directly when it exists (net-zero shared_ptr copy skipped) and call this getter otherwise. |
| 0x80010244 | inv:CameraList_ObjectPlus8 | NOT DONE | - | area 04 (camera list element). Read directly by the owners when the list holds the element; called otherwise (its bounds assert stays the original). |
| 0x800122A0 | inv:ResourceManagerTask_Exec | NOT DONE | - | area 08 (ResourceManagerTask). The spawn gate reads the pending count it leaves (+0x10). |
| 0x800122D4 | inv:ResourceManager_Get | NOT DONE | - | area 08. The gate reads the cached pointer r13+0x2B7C and calls this getter only when it is not cached. |
| 0x80012308 | inv:ResourceManager_Instance | NOT DONE | - | area 08 (function-local static). |
| 0x800128D8 | inv:ResourceManager_RequestAutoKey | NOT DONE | - | area 08 (resource requests; the pending gate is here, the request side is not). |
| 0x8001299C | inv:ResourceManager_Request | NOT DONE | - | area 08 (resource requests). |
| 0x80012A30 | inv:ResourceManager_Recount | NOT DONE | - | area 08: the recount walks the resource map (MSL std::map nodes, iterator 0x80012E90) and polls vcall +0xC; the gate needs only its result. |
| 0x800C9A78 | inv:Slot_SetDataError | PROVEN | NativeSetManager: Slot_SetDataError |  |
| 0x800C9A8C | inv:GlobalLeave_Clear | PROVEN | NativeSetManager: GlobalLeave_Clear |  |
| 0x800C9AB4 | inv:GlobalLeave_Set | PROVEN | NativeSetManager: GlobalLeave_Set |  |
| 0x800C9ADC | inv:GlobalLeave_ClearAll | PROVEN | NativeSetManager: GlobalLeave_ClearAll |  |
| 0x800C9B00 | inv:GlobalLeave_ClearAll2 | PROVEN | NativeSetManager: GlobalLeave_ClearAll2 |  |
| 0x800C9B24 | inv:Slot_HandToLiveObject | NOT DONE | - | boost weak_ptr / shared_ptr plumbing with stack temporaries (one caller, SET GENERATOR); no rule of this area; kept guest. |
| 0x800C9BE0 | inv:Slot_CopyHandle | NOT DONE | - | boost weak handle copy (BK_LARVA, TEnemySetTask); plumbing, kept guest. |
| 0x800C9C04 | inv:WeakHandle_Assign | NOT DONE | - | boost weak_count assign; plumbing, kept guest. |
| 0x800C9C44 | inv:Slot_MarkKilled | PROVEN | NativeSetManager: Slot_MarkKilled |  |
| 0x800C9C58 | inv:Slot_IsGoneForGood | PROVEN | NativeSetManager: Slot_IsGoneForGood |  |
| 0x800C9C7C | inv:Slot_DeleteAux | PROVEN | NativeSetManager: Slot_DeleteAux |  |
| 0x800C9CD0 | sym:SetAdapterState::~SetAdapterState | PROVEN | NativeSetManager: SetAdapterState::~SetAdapterState |  |
| 0x800C9D18 | inv:Slot_SetAux | PROVEN | NativeSetManager: Slot_SetAux |  |
| 0x800C9D20 | inv:Slot_RangePlus100 | PROVEN | NativeObjectRange | NativeObjectRange (installed in the image); its owner against the original words in setobj_contract_tests (f1, both halves). |
| 0x800C9D54 | inv:Slot_IsOutOfRange | PROVEN | NativeObjectRange | NativeObjectRange (installed); oracle case here and through every leave / gadget / release-near case. |
| 0x800C9DD4 | inv:Slot_Reset | PROVEN | NativeSetManager: Slot_Reset |  |
| 0x800C9E4C | inv:Slot_LeaveRequested | PROVEN | NativeSetManager: Slot_LeaveRequested |  |
| 0x800C9EBC | inv:Slot_RemoveRespawnable | PROVEN | NativeSetManager: Slot_RemoveRespawnable |  |
| 0x800C9EEC | inv:Slot_RemoveKilled | PROVEN | NativeSetManager: Slot_RemoveKilled |  |
| 0x800C9F1C | inv:Slot_Remove | PROVEN | NativeSetManager: Slot_Remove |  |
| 0x800C9F6C | inv:SetManagerHolder_Get | PROVEN | NativeSetManager: SetManagerHolder_Get |  |
| 0x800C9FD0 | inv:Slot_Release | PROVEN | NativeSetManager: Slot_Release |  |
| 0x800CA0B8 | inv:Slot_Bind | PROVEN | NativeSetManager: Slot_Bind |  |
| 0x800CA0E0 | inv:Slot_ClearEdited | PROVEN | NativeSetManager: Slot_ClearEdited |  |
| 0x800CA0F4 | inv:Editor_IsActive | PROVEN | NativeSetManager: Editor_IsActive |  |
| 0x800CA0FC | inv:Slot_IsEdited | PROVEN | NativeSetManager: Slot_IsEdited |  |
| 0x800CA10C | inv:Slot_ClassId | PROVEN | NativeSetManager: Slot_ClassId |  |
| 0x800CA118 | inv:Slot_MiscPtr | PROVEN | NativeSetManager: Slot_MiscPtr |  |
| 0x800CA150 | inv:Slot_WriteMisc | PROVEN | NativeSetManager: Slot_WriteMisc |  |
| 0x800CA1A4 | inv:Slot_ReadMisc | PROVEN | NativeSetManager: Slot_ReadMisc |  |
| 0x800CA200 | inv:Slot_Range100 | PROVEN | NativeObjectRange | NativeObjectRange (installed); oracle case here. |
| 0x800CA238 | inv:Slot_LinkU32 | PROVEN | NativeSetManager: Slot_LinkU32 |  |
| 0x800CA248 | inv:Slot_LinkU8 | PROVEN | NativeSetManager: Slot_LinkU8 |  |
| 0x800CA258 | inv:Slot_SavedFlags | PROVEN | NativeSetManager: Slot_SavedFlags |  |
| 0x800CA268 | inv:Slot_FlagsAll | PROVEN | NativeSetManager: Slot_FlagsAll |  |
| 0x800CA284 | inv:Slot_FlagsClear | PROVEN | NativeSetManager: Slot_FlagsClear |  |
| 0x800CA298 | inv:Slot_FlagsSet | PROVEN | NativeSetManager: Slot_FlagsSet |  |
| 0x800CA2AC | inv:Slot_Flags | PROVEN | NativeSetManager: Slot_Flags |  |
| 0x800CA2BC | inv:Slot_RotationRad | PROVEN | NativeSetManager: Slot_RotationRad |  |
| 0x800CA2FC | inv:Slot_Position | PROVEN | NativeSetManager: Slot_Position |  |
| 0x800CA324 | inv:SetManager_StaticInit | NOT DONE | - | static initialiser (.ctors 0x804AAD58), runs before any owner can be installed; it only stores 50.0f and zeroes a word. |
| 0x800CA350 | inv:SetManager_ForEachSaved | PROVEN | NativeSetManager: SetManager_ForEachSaved |  |
| 0x800CA430 | inv:Restrict_Clear | PROVEN | NativeSetManager: Restrict_Clear |  |
| 0x800CA458 | inv:Restrict_Set | PROVEN | NativeSetManager: Restrict_Set |  |
| 0x800CA480 | inv:CommitKills | PROVEN | NativeSetManager: CommitKills |  |
| 0x800CA4B4 | inv:RestartFromCheckpoint | PROVEN | NativeSetManager: RestartFromCheckpoint |  |
| 0x800CA57C | inv:AllLeave_A | PROVEN | NativeSetManager: AllLeave_A |  |
| 0x800CA5C8 | inv:FullReset | PROVEN | NativeSetManager: FullReset |  |
| 0x800CA640 | inv:AllLeave_B | PROVEN | NativeSetManager: AllLeave_B |  |
| 0x800CA68C | inv:LinkHead | PROVEN | NativeSetManager: LinkHead |  |
| 0x800CA6B4 | inv:AssignFactoryIndices | PROVEN | NativeSetManager: AssignFactoryIndices |  |
| 0x800CA720 | inv:Factories_Release | PROVEN | NativeSetManager: Factories_Release |  |
| 0x800CA780 | inv:Factories_Preload | PROVEN | NativeSetManager: Factories_Preload |  |
| 0x800CA7F0 | inv:Factories_MarkUsed | PROVEN | NativeSetManager: Factories_MarkUsed |  |
| 0x800CA8D8 | inv:TrySpawn | PROVEN | NativeSetManager: TrySpawn |  |
| 0x800CA970 | inv:InRange | PROVEN | NativeObjectRange | NativeObjectRange (installed); oracle case here and through every TrySpawn / pass case. |
| 0x800CAA2C | inv:SpawnPass2P | PROVEN | NativeSetManager: SpawnPass2P |  |
| 0x800CAC08 | inv:SpawnPass | PROVEN | NativeSetManager: SpawnPass |  |
| 0x800CADB0 | inv:LinkList_Unlink | PROVEN | NativeSetManager: LinkList_Unlink |  |
| 0x800CAE24 | inv:LinkList_Rebuild | PROVEN | NativeSetManager: LinkList_Rebuild |  |
| 0x800CAEAC | inv:LinkList_RebuildAll | PROVEN | NativeLinkGroups | NativeLinkGroups (installed; native_link_groups_tests). The owners here call it through its address. |
| 0x800CAEF0 | inv:SetId_Free | PROVEN | NativeSetManager: SetId_Free |  |
| 0x800CAF38 | inv:SetManager_Clear | PROVEN | NativeSetManager: SetManager_Clear |  |
| 0x800CB044 | inv:SetId_Load | PROVEN | NativeSetManager: SetId_Load |  |
| 0x800CB0EC | inv:Layout_LoadLayer | PROVEN | NativeSetManager: Layout_LoadLayer |  |
| 0x800CB1A4 | inv:Layout_LoadFile | PROVEN | NativeSetManager: Layout_LoadFile |  |
| 0x800CB378 | inv:SetManager_Dtor | NOT DONE | - | one-time object lifetime (delete[] / __destroy_new_array of guest objects at program exit); kept guest. |
| 0x800CB424 | inv:Slot_Dtor | NOT DONE | - | slot destructor run by __destroy_new_array; kept guest. |
| 0x800CB474 | inv:SetManager_Ctor | NOT DONE | - | SetManager ctor: new[] / __construct_new_array with guest ctor pointers and a pool-2 heap block; heap order is gameplay-visible and runs once; kept guest. |
| 0x800CB598 | inv:Entry_Ctor | NOT DONE | - | entry ctor (array construction element); kept guest with its ctor. |
| 0x800CB5D8 | inv:Slot_Ctor | NOT DONE | - | slot ctor (array construction element); kept guest with its ctor. |
| 0x800CB62C | inv:Path_ds1 | PROVEN | NativeSetManager: Path_ds1 |  |
| 0x800CB65C | inv:Path_hrd | PROVEN | NativeSetManager: Path_hrd |  |
| 0x800CB68C | inv:Path_nrm | PROVEN | NativeSetManager: Path_nrm |  |
| 0x800CB6BC | inv:Path_cmn | PROVEN | NativeSetManager: Path_cmn |  |
| 0x800CB6EC | inv:SetIdRecord_Swap | PROVEN | NativeSetManager: SetIdRecord_Swap |  |
| 0x800CB728 | inv:SetIdHeader_Swap | PROVEN | NativeSetManager: SetIdHeader_Swap |  |
| 0x800CB750 | inv:LayoutHeader_Swap | PROVEN | NativeSetManager: LayoutHeader_Swap |  |
| 0x800CB794 | sym:SetManagerTask exec (vtable 0x80523D3C +0xC) | PROVEN | NativeSetManager: SetManagerTask::Exec |  |
| 0x800CB7C8 | sym:SetManagerTask dtor (vtable +8) | NOT DONE | - | SetManagerTask dtor (task plumbing); kept guest. |
| 0x800CB820 | sym:SetManagerTask ctor | NOT DONE | - | SetManagerTask ctor (task plumbing, stage build); kept guest. |
| 0x800CB864 | inv:Holder_ForEachSaved | PROVEN | NativeSetManager: Holder_ForEachSaved |  |
| 0x800CB890 | inv:Holder_EndEvent | PROVEN | NativeSetManager: Holder_EndEvent |  |
| 0x800CB8C0 | inv:Holder_BeginEvent | PROVEN | NativeSetManager: Holder_BeginEvent |  |
| 0x800CB8F0 | inv:Holder_CommitKills | PROVEN | NativeSetManager: Holder_CommitKills |  |
| 0x800CB91C | inv:Holder_Unlink | PROVEN | NativeSetManager: Holder_Unlink |  |
| 0x800CB948 | inv:Holder_LinkHead | PROVEN | NativeSetManager: Holder_LinkHead |  |
| 0x800CB97C | inv:SpawnGate | PROVEN | NativeSetManager: SpawnGate |  |
| 0x800CBA3C | inv:Holder_RestartFromCheckpoint | PROVEN | NativeSetManager: Holder_RestartFromCheckpoint |  |
| 0x800CBA84 | inv:LinkSwitchTable_Get | PROVEN | NativeSetManager: LinkSwitchTable_Get |  |
| 0x800CBAB8 | inv:LinkSwitchTable_Instance | PROVEN | NativeSetManager: LinkSwitchTable_Instance |  |
| 0x800CBB04 | inv:LinkSwitchTable_Dtor | NOT DONE | - | link-switch table atexit dtor; kept guest. |
| 0x800CBB40 | inv:Holder_AllLeave_A | PROVEN | NativeSetManager: Holder_AllLeave_A |  |
| 0x800CBB80 | inv:Holder_FullReset | PROVEN | NativeSetManager: Holder_FullReset |  |
| 0x800CBBC8 | inv:Holder_AllLeave_B | PROVEN | NativeSetManager: Holder_AllLeave_B |  |
| 0x800CBC08 | inv:Holder_Unload | PROVEN | NativeSetManager: Holder_Unload |  |
| 0x800CBC54 | inv:Holder_LoadLayout | PROVEN | NativeSetManager: Holder_LoadLayout |  |
| 0x800CBD88 | inv:SetManagerHolder_Dtor | NOT DONE | - | holder atexit dtor (program exit); kept guest. |
| 0x800CBDF0 | inv:SetManagerHolder_Ctor | NOT DONE | - | holder ctor: operator new(0x42C) + SetManager ctor, once per program; kept guest (called by the native holder getter on first use). |
| 0x8015AB4C | inv:Gadget::Kill | PROVEN | NativeSetManager: Gadget::Kill |  |
| 0x8015AB78 | inv:Gadget::Remove | PROVEN | NativeSetManager: Gadget::Remove |  |
| 0x8015ABA4 | inv:Gadget::RemoveRespawnable | PROVEN | NativeSetManager: Gadget::RemoveRespawnable |  |
| 0x8015ABD0 | inv:Gadget::SetDataError | PROVEN | NativeSetManager: Gadget::SetDataError |  |
| 0x8015ABFC | inv:Gadget::IsOutOfRange | PROVEN | NativeSetManager: Gadget::IsOutOfRange |  |
| 0x8015AC3C | inv:Gadget::LeaveRequested | PROVEN | NativeSetManager: Gadget::LeaveRequested |  |
| 0x8015AC7C | sym:Gadget::IsFinished (vtable +0x1C) | PROVEN | NativeSetManager: Gadget::IsFinished |  |
| 0x8015AD28 | sym:Gadget::Update (vtable +0xC exec) | PROVEN | NativeSetManager: Gadget::Update |  |
| 0x8015AD8C | sym:Gadget::~Gadget | PROVEN | NativeSetManager: Gadget::~Gadget |  |
| 0x8015AE00 | sym:Gadget::Gadget(Task*, slot) | PROVEN | NativeSetManager: Gadget::Gadget |  |
| 0x80168AF4 | sym:GadgetPickup::SetPickupBaseTask ctor | NOT DONE | - | GadgetPickup::SetPickupBaseTask ctor: area 02 pickup family; it reaches the native Gadget ctor through its address. |
| 0x80169558 | inv:LinkSwitchTable_ResetUncommitted | NOT DONE | - | link-switch table reset (area 02 data, 110 users); called through its address. |
| 0x801695D8 | inv:LinkSwitchTable_ResetAll | NOT DONE | - | link-switch table reset all (area 02 data); called through its address. |
| 0x80169FC8 | inv:OutsideAllCameras | PROVEN | NativeSetManager: OutsideAllCameras |  |
| 0x801780AC | inv:Stage_IsRunning | REPLACED-BY-DESIGN | - | area 06 function; the spawn gate reads the same byte ([r13+0x3EC8]+0x14, 0 without a stage object) inline. The function itself stays guest for its 6 other callers. |
| 0x801ED720 | inv:LinkGroup_Hold | PROVEN | NativeSetManager: LinkGroup_Hold |  |
| 0x801ED778 | inv:LinkCtx_Dtor | PROVEN | NativeSetManager: LinkCtx::~LinkCtx |  |
| 0x801ED7C0 | inv:LinkGroup_ReleaseNear | PROVEN | NativeSetManager: LinkGroup_ReleaseNear |  |
| 0x801ED838 | inv:LinkCtx2_Dtor | PROVEN | NativeSetManager: LinkCtxNear::~LinkCtxNear |  |
| 0x801ED894 | inv:LinkCtx2_Ctor | PROVEN | NativeSetManager: LinkCtxNear::LinkCtxNear |  |
| 0x801ED8B8 | inv:LinkGroup_Release | PROVEN | NativeSetManager: LinkGroup_Release |  |
| 0x801ED910 | inv:cb_Hold | PROVEN | NativeSetManager: LinkCb_Hold |  |
| 0x801ED970 | inv:cb_ReleaseNear | PROVEN | NativeSetManager: LinkCb_ReleaseNear |  |
| 0x801EDA30 | inv:cb_Release | PROVEN | NativeSetManager: LinkCb_Release |  |

Totals: NOT DONE 25, PROVEN 105, REPLACED-BY-DESIGN 1 (of 131); owners in NativeSetManager: 100
