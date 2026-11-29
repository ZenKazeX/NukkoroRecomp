# asyncio inventory: every guest function of area 08 -> native

Generated from `distance-streaming-re\08-async-io-cri-dvd\functions.tsv` (337 rows) by `.build/ds-scratch/inventory.py`
(untracked scratch). Status: PROVEN (native, with an oracle against the original instructions), NATIVE-UNPROVEN,
REPLACED-BY-DESIGN (the original's mechanism no longer exists; the observable result is produced by the named native
code), NOT DONE (runs as game code; reason given). "In scope" = groups BGREAD, SYNCFILE, RTFS, THREAD, DISCERR (91
functions); CRI_*, SND*, ARAM_* and MOVIE (246) are outside this piece (the brief: CRI stays).

| | PROVEN | NATIVE-UNPROVEN | REPLACED-BY-DESIGN | NOT DONE |
|---|---|---|---|---|
| in scope (91) | 13 | 0 | 14 | 64 |
| all 337 | 13 | 0 | 14 | 310 |

"NOT DONE" in scope is mostly RenderWare's RtFS manager / RwF* layer and boot-once constructors: translated game code
with no I/O of its own above the native device, kept so the heap and registry call order stays the original's.
The new code of this piece is in rows 0x801E2A28 / 0x801E2B88 (exists gate), 0x80045150 (BgReadSizes), and the
Prefetcher attached to 0x8047B874 (open).

| address | name (RE record) | group | native | status | reason / proof |
|---|---|---|---|---|---|
| 0x80036EC0 | Movie_Start [inv] | MOVIE | game code | NOT DONE | out of scope: Sofdec (CRI) |
| 0x80037200 | ReadMgrFilter_Get [inv] | BGREAD | game code (called by the W2 owner and NativeOne) | NOT DONE | lazy getter of the 8-byte filter object; registers its dtor with the static-destructor list (guest state); no host work to move |
| 0x80044E5C | FileLength [inv] | SYNCFILE | game code over the native RtGCNFS open/close | NOT DONE | RwFopen + length + RwFclose: no I/O of its own (the device is native) |
| 0x80044EA8 | Exists_RwFexist [inv] | SYNCFILE | game code | NOT DONE | the boot-time exists filter, replaced at 0x801E26A8 before any background request; never reached after boot |
| 0x80044ED4 | DirScan [inv] | SYNCFILE | NativeDirectoryScan (native_directory_scan.cpp) | PROVEN | existing owner, native_directory_scan_tests; debug movie list only |
| 0x80045014 | OpenFileStream [inv] | BGREAD | game code (NativeOne Open calls it) | NOT DONE | RenderWare stream open; belongs with the RW stream readers (archives piece seam) |
| 0x8004506C | BGRead_Request [inv] | BGREAD | game code; its filter call reaches ds_asyncio::serve_exists | NOT DONE | thin admission glue: the filter through its pointer (+4), then the enqueue; the filter itself is native |
| 0x800450C4 | LoadWholeFileSync [inv] | BGREAD | NativeOne whole-file read (native_one.cpp, batch 4d) + Prefetcher page-in at its open | PROVEN | native_one_tests; RwFread through read_sync |
| 0x80045150 | BGRead_ReadLoop [inv] | BGREAD | NativeRtGcnFs chunked read (native_rtgcnfs.cpp); ds_asyncio::BgReadSizes | PROVEN | native_bg_read_tests (bytes, records, frames); ds_asyncio_tests (reported size) |
| 0x80045248 | BGReadMgr_Create [inv] | BGREAD | game code | NOT DONE | boot-once creation of the manager Task |
| 0x800452B8 | ReadMgrFilter_Ctor [inv] | BGREAD | game code | NOT DONE | boot-once filter ctor (stores the RwFexist default) |
| 0x800452C8 | BGReadMgr_Dtor [inv] | BGREAD | game code | NOT DONE | manager dtor; never runs (the manager lives for the whole run) |
| 0x80045320 | BGRead_SetPause [inv] | BGREAD | game code | NOT DONE | read pause setter: one byte store and a debug printf; semantics kept and documented (README 2.5) |
| 0x80045370 | BGReadMgr_SetBusy [inv] | BGREAD | game code (called by the W2 owner) | NOT DONE | "File Loading" registry entry, kind 1 (its only reader asks kind 2); kept as a guest call so the registry stays identical |
| 0x800453E0 | BGReadMgr_Update [inv] | BGREAD | NativeExpandJobs W2 owner (native_expand_jobs.cpp) | PROVEN | native_expand_jobs_tests (W2 section, original words); census runs |
| 0x80045520 | BGRead_Enqueue [inv] | BGREAD | game code | NOT DONE | enqueue: alloc 0x60 + strcpy + list append; heap call order is gameplay state; candidate for a frame-exact owner |
| 0x800455FC | BGReadMgr_Ctor [inv] | BGREAD | game code | NOT DONE | boot-once manager ctor (clears lists and pause) |
| 0x80045680 | TBGRead_Step [inv] | BGREAD | NativeExpandJobs::publish_read | REPLACED-BY-DESIGN | no TBGRead object (W2): the step runs at the reaper with the native read; native_expand_jobs_tests |
| 0x800456EC | TBGRead_Finish [inv] | BGREAD | NativeExpandJobs::publish_read | REPLACED-BY-DESIGN | as 0x80045680 |
| 0x80045714 | TBGRead_Dtor [inv] | BGREAD | NativeExpandJobs::publish_read (in-flight -1) | REPLACED-BY-DESIGN | no TBGRead object; lifted build: fault if entered (native-owners-r2) |
| 0x80045778 | TBGRead_Ctor [inv] | BGREAD | NativeExpandJobs W2 update owner (in-flight +1, job queued) | REPLACED-BY-DESIGN | no TBGRead object; lifted build: fault if entered (native-owners-r2) |
| 0x8004580C | FileCtlTask_Update [inv] | BGREAD | game code | NOT DONE | completion Task update: RwFclose + the requester callback (game logic boundary) |
| 0x80045890 | FileCtlTask_New [inv] | BGREAD | NativeExpandJobs::publish_read | REPLACED-BY-DESIGN | the 0x48 Task built in C++ with the game Task ctor |
| 0x800458F0 | FileCtlTask_Ctor [inv] | BGREAD | NativeExpandJobs::publish_read | REPLACED-BY-DESIGN | its field writes in C++ (worker word 0); native_expand_jobs_tests |
| 0x8004599C | FileCtlTask_Dtor [inv] | BGREAD | game code | NOT DONE | Task dtor |
| 0x80051238 | RwAppFS_Init [inv] | RTFS | game code | NOT DONE | boot-once RW file system init |
| 0x800512C4 | FreeNormPath [inv] | RTFS | game code | NOT DONE | RW path helper (free) |
| 0x80051304 | NormPath [inv] | RTFS | game code | NOT DONE | RW path normaliser for RwStreamOpen (archives seam) |
| 0x800514CC | RwFopen_wrap [inv] | SYNCFILE | game code | NOT DONE | RwFopen wrapper |
| 0x80051938 | NormPath_wrap [inv] | RTFS | game code | NOT DONE | wrapper |
| 0x80051958 | FreeNormPath_wrap [inv] | RTFS | game code | NOT DONE | wrapper |
| 0x801D4FB8 | SndApi_BgmDefaultVolume [inv] | SNDAPI | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D4FD8 | SndApi_BgmSetVolume [inv] | SNDAPI | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D5474 | SndApi_BgmStop [inv] | SNDAPI | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D5494 | SndApi_BgmPlayName [inv] | SNDAPI | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D54B8 | SndApi_BgmStop2 [inv] | SNDAPI | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D54D8 | SndApi_BgmPlayStage [inv] | SNDAPI | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D54FC | SndApi_VoiceStopAll [inv] | SNDAPI | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D551C | SndApi_VoiceStopId [inv] | SNDAPI | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D5540 | SndApi_VoicePlay [inv] | SNDAPI | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D556C | SndApi_BgmName [inv] | SNDAPI | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D558C | SndApi_Resume [inv] | SNDAPI | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D55AC | SndApi_Pause [inv] | SNDAPI | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D55CC | SndApi_BgmStopMain [inv] | SNDAPI | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D55EC | SndApi_JinglePlay [inv] | SNDAPI | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D68EC | SndApi_Destroy [inv] | SNDAPI | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D690C | SndApi_Recreate [inv] | SNDAPI | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D6D54 | BgmSeamless_Start [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D6DEC | BgmSeamless_Delete [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D6E14 | TObjSERIF_Update [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D6EA4 | TObjSERIF_Dtor [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D6F60 | TObjSERIF_Reset [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D6FEC | TObjSERIF_Ctor [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D7094 | TObjBGM_Update [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D7428 | TObjBGM_FadeOut [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D74C8 | TObjBGM_Stop [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D7534 | TObjBGM_SetName [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D758C | TObjBGM_Start [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D769C | TObjBGM_Dtor [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D7734 | TObjBGM_Reset [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D77F8 | TObjBGM_Ctor [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D78A0 | Bgm_DefaultVolume [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D78E4 | Bgm_SetVolume [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D790C | Bgm_Stop [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D7950 | Bgm_PlayName [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D79DC | Snd_SetMode [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D7B4C | Voice_StopAll [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D7BD0 | Voice_StopId [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D7C64 | Voice_Choose [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D7DF0 | Voice_Play [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D7EAC | Bgm_GetStatus [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D7F80 | Snd_Resume [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D8058 | Snd_Pause [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D8140 | Bgm_Stop2 [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D81B0 | Bgm_PlayStage [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D824C | Bgm_StopMain [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D8278 | Bgm_Name [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D82CC | Bgm_PlayOnMain [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D8314 | Snd_ResetAll [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D8390 | Snd_DeleteTasks [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D844C | Voice_LoadArchive [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D868C | Snd_Frame [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D86AC | Snd_Free [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801D874C | Snd_CriInit [inv] | SNDGAME | game code | NOT DONE | out of scope: sound layer over CRI |
| 0x801E2A28 | Exists_BakedTable [inv] | BGREAD | ds_asyncio::serve_exists (owner, SHADOW_DS_NAME_GATE=1); NameListGate::exists (pure) | PROVEN | ds_asyncio_tests: every name and variants against the original words, frame bytes included; negative controls |
| 0x801E2B54 | BakedTableIndex_Get [inv] | BGREAD | game code | NOT DONE | boot-once lazy getter |
| 0x801E2B88 | BakedTableIndex_Build [inv] | BGREAD | NameListGate::NameListGate (pure model; the guest still builds the index once at boot) | PROVEN | ds_asyncio_tests: all 27 index words equal; negative control (forward build) |
| 0x8032D138 | DiscErr_LoadHold [inv] | DISCERR | NativeDiscError owner | PROVEN | existing owner (gekko_core_tests); never holds |
| 0x8032D150 | Reset_Init [inv] | DISCERR | game code | NOT DONE | reset-button retrace callback (not disc code) |
| 0x8032D3D4 | DiscErr_RtFSCallback [inv] | DISCERR | NativeDiscError owner | PROVEN | existing owner (gekko_core_tests) |
| 0x8032D444 | DiscErr_DriveCheck [inv] | DISCERR | game code | NOT DONE | per-frame drive check; the native drive never reports an error |
| 0x8032E200 | DiscErr_ReserveBackup [inv] | DISCERR | game code | NOT DONE | ARAM backup reservation for the error screen |
| 0x8032E254 | DiscErr_Init [inv] | DISCERR | game code | NOT DONE | boot-once queue init |
| 0x8035A014 | SchedHook_Leave [inv] | THREAD | not called | REPLACED-BY-DESIGN | empty bracket around the TBGRead new; W2 builds no object |
| 0x8035A018 | SchedHook_Enter [inv] | THREAD | not called | REPLACED-BY-DESIGN | as 0x8035A014 |
| 0x8035A01C | Thread_Entry [inv] | THREAD | none (no worker threads) | REPLACED-BY-DESIGN | lifted build: fault if entered (native-owners-r2) |
| 0x8035A0BC | Thread_FinishDefault [inv] | THREAD | none | REPLACED-BY-DESIGN | empty finish of a worker that no longer exists |
| 0x8035A0C8 | Thread_Dtor [inv] | THREAD | none (no worker objects) | REPLACED-BY-DESIGN | lifted build: fault if entered (native-owners-r2) |
| 0x8035A15C | Thread_Ctor [inv] | THREAD | NativeExpandJobs Thread ctor hook (modes 1-2 only) | REPLACED-BY-DESIGN | no worker objects in the default mode; lifted build: fault if entered |
| 0x8035A2DC | ThreadMgr_Reap [inv] | THREAD | game code; W2 / expand publication at its entry (declining hook) | NOT DONE | the reaper itself stays guest; the publication point is its entry |
| 0x8035A370 | ThreadMgr_Unregister [inv] | THREAD | game code | NOT DONE | slot table, unused by native jobs |
| 0x8035A390 | ThreadMgr_Register [inv] | THREAD | game code | NOT DONE | slot table, unused by native jobs |
| 0x803B7240 | ADXT_Finish | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803B72D8 | ADXT_Init | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803B7400 | adxt_exec_fssvr | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803B7424 | adxt_exec_tsvr | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803B7448 | adxt_exec_main_thrd | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803BE1E0 | ADXT_ExecFsSvr | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803BE430 | ADXT_ExecLscSvr | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803BE458 | ADXT_ResetEntry | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803BE510 | ADXT_SetSeamlessLp | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803BE570 | ADXT_StartSeamless | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803BE620 | ADXT_EntryFname | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C08D0 | ADXSTM_SetSj | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C0960 | ADXSTM_SetPause | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C0968 | ADXSTM_SetReqRdSize | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C0974 | ADXSTM_SetBufSize | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C0984 | fn_803BF934 | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C09A4 | ADXSTM_ExecServer | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C0A20 | ADXSTMF_ExecHndl | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C0C24 | adxstmf_stat_exec | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C1040 | ADXSTM_SetEos | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C105C | ADXSTM_EntryEosFunc | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C1068 | ADXSTM_Stop | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C112C | ADXSTM_StopNw | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C119C | ADXSTM_Start2 | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C1224 | ADXSTM_Start | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C12A8 | ADXSTM_Tell | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C12C4 | ADXSTM_Seek | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C12E4 | ADXSTM_GetStat | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C12F0 | ADXSTM_ReleaseFile | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C1434 | ADXSTM_ReleaseFileNw | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C14C8 | ADXSTM_BindFile | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C1538 | ADXSTM_BindFileNw | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C1598 | adxstm_Destroy | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C1794 | ADXSTM_Destroy | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C17B4 | adxstm_Create | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C1A28 | ADXSTM_Create | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C1A48 | ADXSTM_Finish | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C1A90 | ADXSTM_Init | CRI_ADXSTM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C1AE0 | ADXT_SetOutputMono | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C1F80 | ADXT_SetLnkSw | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C21BC | ADXT_GetTranspose | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C21C0 | ADXT_SetTranspose | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C21C4 | ADXT_Pause | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C23D0 | ADXT_ExecServer | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C2528 | ADXT_SetDefSvrFreq | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C25BC | ADXT_SetOutVol | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C26AC | ADXT_SetOutPan | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C27D0 | ADXT_GetNumChan | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C28B8 | ADXT_GetNumSmpl | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C29C8 | adxt_GetTime | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C2F38 | ADXT_GetStat | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C2F90 | ADXT_Stop | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C3098 | ADXT_StopWithoutLsc | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C3350 | adxt_start_stm | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C34A4 | adxt_start_sj | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C3588 | ADXT_DestroyAll | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C35EC | adxt_Destroy | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C38B0 | ADXT_Destroy | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C38E8 | adxt_Create | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C3D34 | ADXT_Create | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C3D94 | ADXT_StartFname | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C3E40 | ADXT_StartAfs | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C3F4C | adxt_ExecHndl | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C4290 | ADXT_ExecHndl | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C42C8 | adxt_stat_decinfo | CRI_ADXT | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C5118 | ADXM_SetupThrd | CRI_ADXM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C5330 | adxm_exec_mwidle | CRI_ADXM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C53FC | adxm_exec_fs | CRI_ADXM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C5454 | adxm_exec_vsync | CRI_ADXM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C5504 | adxm_exec_safe | CRI_ADXM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C5534 | adxm_border_cb | CRI_ADXM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C55F0 | adxm_unlock_cb | CRI_ADXM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C565C | adxm_lock_cb | CRI_ADXM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C5710 | ADXM_ExecMain | CRI_ADXM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C5750 | ADXGC_SetupDvdFs | CRI_ADXGC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C5964 | ADXRNA_ExecServer | ARAM_RING | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x803C61D0 | ADXF_Finish | CRI_ADXF | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C6274 | ADXF_Init | CRI_ADXF | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C6328 | ADXF_Ocbi | CRI_ADXF | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C6348 | adxf_GetFnameRangeEx | CRI_ADXF | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C65D8 | ADXF_GetFnameRangeEx | CRI_ADXF | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C6640 | ADXF_ExecServer | CRI_ADXF | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C67D8 | adxf_ReadNw32 | CRI_ADXF | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C6AB4 | adxf_CloseAll | CRI_ADXF | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C6B10 | ADXF_CloseAll | CRI_ADXF | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C6B38 | adxf_Close | CRI_ADXF | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C6E14 | adxf_OpenAfs | CRI_ADXF | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C70C4 | adxf_OpenRange | CRI_ADXF | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C7304 | adxf_GetPtStat | CRI_ADXF | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C7770 | ADXF_GetPtStat | CRI_ADXF | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C77B0 | adxf_CloseLdptnwHn | CRI_ADXF | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C77F8 | adxf_LoadPtBothNw | CRI_ADXF | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C7B40 | ADXF_LoadPartitionNw | CRI_ADXF | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C7BE8 | cvFsEntryErrFunc | CRI_CVFS | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C7C1C | cvFsGetFileSize | CRI_CVFS | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C80C0 | cvFsGetStat | CRI_CVFS | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C8180 | cvFsExecServer | CRI_CVFS | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C81E8 | cvFsStopTr | CRI_CVFS | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C8290 | cvFsReqRd | CRI_CVFS | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C8350 | cvFsSeek | CRI_CVFS | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C8410 | cvFsTell | CRI_CVFS | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C84D0 | cvFsClose | CRI_CVFS | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C858C | cvFsOpen | CRI_CVFS | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C8BF0 | cvFsSetDefDev | CRI_CVFS | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C8D24 | cvFsAddDev | CRI_CVFS | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C8FE0 | LSC_CallErrFunc | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C90A0 | LSC_EntryErrFunc | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C90D4 | LSC_UnlockCrs | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C90F4 | LSC_LockCrs | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C9114 | LSC_SetLpFlg | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C9150 | LSC_CallStatFunc | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C9190 | LSC_SetFlowLimit | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C9234 | LSC_GetStat | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C9278 | LSC_ExecServer | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C92E4 | LSC_Stop | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C93A0 | LSC_Start | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C94B4 | LSC_ResetEntry | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C9508 | LSC_EntryFileRange | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C973C | LSC_SetStmHndl | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C9744 | LSC_Destroy | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C981C | LSC_Create | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C99A8 | LSC_Finish | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C9A4C | LSC_Init | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803C9AC4 | lsc_ExecHndl | CRI_LSC | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CBFB8 | SVM_TestAndSet | CRI_SVM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CC0CC | SVM_Finish | CRI_SVM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CC194 | SVM_Init | CRI_SVM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CC24C | SVM_ExecSvrMwIdle | CRI_SVM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CC2DC | SVM_ExecSvrMain | CRI_SVM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CC36C | SVM_ExecSvrFs | CRI_SVM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CC3FC | SVM_ExecSvrVsync | CRI_SVM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CC48C | SVM_SetCbUnlock | CRI_SVM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CC49C | SVM_SetCbLock | CRI_SVM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CC4F0 | SVM_SetCbBdr | CRI_SVM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CC5F4 | SVM_SetCbSvrId | CRI_SVM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CC7D0 | SVM_DelCbSvr | CRI_SVM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CC970 | SVM_SetCbSvr | CRI_SVM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CCB2C | SVM_CallErr1 | CRI_SVM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CCB84 | SVM_CallErr | CRI_SVM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CCC5C | SVM_Unlock | CRI_SVM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CCCEC | SVM_Lock | CRI_SVM | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CDAD8 | gcci_rd_cbfn | CRI_GCCI | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CDADC | gcCiGetNumTr | CRI_GCCI | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CDB3C | gcCiSetSctLen | CRI_GCCI | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CDC20 | gcCiGetSctLen | CRI_GCCI | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CDC80 | gcCiGetStat | CRI_GCCI | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CDCE4 | gcCiStopTr | CRI_GCCI | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CDE84 | gcCiReqRd | CRI_GCCI | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CE2AC | gcCiTell | CRI_GCCI | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CE30C | gcCiSeek | CRI_GCCI | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CE3D8 | gcCiClose | CRI_GCCI | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CE59C | gcCiOpen | CRI_GCCI | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CE7AC | gcCiGetFileSize | CRI_GCCI | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CE910 | gcCiEntryErrFunc | CRI_GCCI | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CE924 | gcCiExecServer | CRI_GCCI | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CEB08 | gcCiSetRdMode | CRI_GCCI | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x803CEEB4 | AXRNA_ExecServer | ARAM_RING | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x803CEF10 | AXRNA_ExecHndl | ARAM_RING | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x803CF260 | axrna_end_flash | ARAM_RING | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x803CF32C | axrna_end_trans | ARAM_RING | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x803CF408 | axrna_update_play | ARAM_RING | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x803D0350 | AXRNA_Init | ARAM_RING | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x803D0530 | RNARES_Finish | ARAM_RING | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x803D069C | RNARES_Init | ARAM_RING | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x80404408 | MWSTM_ReqStop | CRI_MWSFD | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x80404568 | MWSFSEE_StartFnameSub2 | CRI_MWSFD | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x8040456C | MWSFSEE_StartFnameSub1 | CRI_MWSFD | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x80408174 | mwSfdStartFnameSub | CRI_MWSFD | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x80408450 | mwSfdStartFname | CRI_MWSFD | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x804084D4 | mwPlyStartFname | CRI_MWSFD | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x80408B30 | MWSFSVR_DecodeServer | CRI_MWSFD | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x80408C44 | MWSFSVR_IdleThrdProc | CRI_MWSFD | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x80408C98 | MWSFSVR_MainThrdProc | CRI_MWSFD | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x80408CEC | MWSFSVR_VsyncThrdProc | CRI_MWSFD | game code (CRI) | NOT DONE | out of scope: CRI stays (brief); its file device is native (native_cri_file_device) |
| 0x80412764 | Motion_PurgeAll [inv] | ARAM_MOTION | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x80413970 | Motion_ClipPtr [inv] | ARAM_MOTION | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x80413A24 | Motion_BankUnload [inv] | ARAM_MOTION | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x80414290 | Motion_ClipRelease [inv] | ARAM_MOTION | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x80414368 | Motion_ClipAcquire [inv] | ARAM_MOTION | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x80414588 | Motion_BankToAram [inv] | ARAM_MOTION | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x80422234 | Aram_FetchSync [inv] | ARAM_MOTION | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x804222C0 | Aram_UploadSync [inv] | ARAM_MOTION | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x80422344 | Aram_DoneCb [inv] | ARAM_MOTION | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x80422350 | AramPool_FreeBlock [inv] | ARAM_MOTION | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x804223B8 | AramPool_Alloc [inv] | ARAM_MOTION | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x80422550 | AramPool_Destroy [inv] | ARAM_MOTION | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x804225B0 | AramPool_Create [inv] | ARAM_MOTION | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x80422614 | AramPool_FreeNode [inv] | ARAM_MOTION | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x8043BACC | gcaxAramDma | ARAM_GCAX | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x8043BBBC | gcax zero-block upload [inv] | ARAM_GCAX | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x8043BC9C | gcax ARQ completion [inv] | ARAM_GCAX | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x8043F744 | gcax bank memory init [inv] | ARAM_GCAX | game code / native arenas | NOT DONE | out of scope: ARAM transfers (not file I/O) |
| 0x8047A5E8 | _rtFSInit | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047A6E8 | _rtGetFileNameFromDeviceName | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047A74C | (not a function) | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047A76C | _rtFSBuildFileName | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047A840 | _rtFSFileExists | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047A898 | isEOF (fs+0x44) | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047A8E4 | register/unregister callback caller | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047A94C | RtFileSystemSetDeviceName | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047AAA0 | RtFSManagerOpen | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047AAD0 | RtFSManagerClose | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047AB98 | _rtFSManagerIsNewFSRegistrable | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047ABFC | RtFSManagerRegister | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047ACC4 | RtFSManagerGetFileSystemFromName | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047AD58 | _rtFSManagerIsFSNameInUse | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047AE1C | _rtFSManagerFOpenOnFS | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047AFA0 | RtFSManagerFOpen | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047B014 | RtFSManager getter [inv] | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047B020 | _rtGetFileSystemFromDeviceName | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047B094 | RtFSManagerGetFileSystemFromFileName | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047B1B8 | RtFSManagerSetDefaultFileSystem | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047B1C8 | RwFopen | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047B3D8 | RwFclose | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047B430 | RwFread | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047B478 | RwFwrite | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047B4C0 | RwFseek | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047B568 | RwFgets | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047B6A0 | RwFeof | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047B6CC | RwFexist | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047B818 | fsGetObject (fs+0x14) | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047B83C | fsGetDeviceName (fs+0x1C) | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047B844 | fsClose (fs+0x18) | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047B874 | RtGCNFS open (fs+0x28) | RTFS | NativeRtGcnFs open owner (+ the Prefetcher observer) | PROVEN | native_rtgcnfs_tests |
| 0x8047B988 | RtGCNFS close (fs+0x2C) | RTFS | NativeRtGcnFs close owner | PROVEN | native_rtgcnfs_tests |
| 0x8047B9C0 | RtGCNFS read callback | RTFS | NativeRtGcnFs read owner | REPLACED-BY-DESIGN | no DVD command: the transfer copies at once |
| 0x8047B9C8 | RtGCNFS submit | RTFS | NativeRtGcnFs read owner (transfer) | REPLACED-BY-DESIGN | no DVDReadAsyncPrio, no drive poll |
| 0x8047BC60 | RtGCNFS read (fs+0x30) | RTFS | NativeRtGcnFs read owner / read_sync | PROVEN | native_rtgcnfs_tests (also through read_sync) |
| 0x8047C0A0 | RtGCNFS write (fs+0x34) | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047C0B0 | RtGCNFS setPosition (fs+0x38) | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047C1A4 | RtGCNFS sync (fs+0x3C) | RTFS | NativeRtGcnFs sync owner | PROVEN | native_rtgcnfs_tests |
| 0x8047C3D4 | RtGCNFS abort (fs+0x40) | RTFS | NativeRtGcnFs abort owner | PROVEN | native_rtgcnfs_tests |
| 0x8047C3FC | RtGCNFS getStatus (fs+0x48) | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047C43C | RtGCNFS fExists (fs+0x4C) | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |
| 0x8047C45C | RtGCNFSystemInit | RTFS | game code | NOT DONE | RenderWare RtFS manager / RwF* layer above the native device; no I/O of its own |

## DVD SDK removal census

Every function of the SDK's DVD library, __OSGetDIConfig, the OS disc-reboot path, and the former DVD callers' devices.
REMOVED = no translated body in the image (pruned: no live caller). REPLACED = a native owner: for a DVD SDK entry point a
REFUSING owner (entering it stops the run; its former callers read through NativeFileApi::device_read), for a caller's
device the native owner that serves it without a DVD call. STILL REACHED = translated DVD code in the image (none).
KEPT = translated code of a caller's device that makes no DVD call. Generated by `.build/ds-scratch/dvd/census_md.py`.

Census source: `recomp_pruned.csv` (generated-code prune list of this branch's release (lifted) image).
Calls of a DVD SDK function in the generated code (outside its own thunk): none.

| group | REMOVED | REPLACED | STILL REACHED | KEPT (no DVD call) |
|---|---|---|---|---|
| OS: DI configuration | 0 | 1 | 0 | 0 |
| OS: reboot from disc (__OSBootDol path) | 8 | 0 | 0 | 0 |
| DVD SDK library (dvdlow, dvdfs, dvd, dvdqueue, dvderror, fstload) | 106 | 22 | 0 | 0 |
| caller: CRI gcCi device | 9 | 14 | 0 | 3 |
| caller: RenderWare RtGCNFS device | 33 | 5 | 0 | 8 |
| caller: disc-error / cover screen | 16 | 2 | 0 | 4 |
| caller: game directory scan | 0 | 1 | 0 | 0 |

| address | group | function | image | verdict | how |
|---|---|---|---|---|---|
| 0x80044ED4 | caller: game directory scan | the game's directory scan | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x8032D138 | caller: disc-error / cover screen | the disc-error screen's load hold query | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x8032D150 | caller: disc-error / cover screen | __sinit_glDraw2_cpp | EMITTED | KEPT | translated, makes no DVD call |
| 0x8032D17C | caller: disc-error / cover screen | fn_8032D17C | EMITTED | KEPT | translated, makes no DVD call |
| 0x8032D1D0 | caller: disc-error / cover screen | fn_8032D1D0 | EMITTED | KEPT | translated, makes no DVD call |
| 0x8032D3D4 | caller: disc-error / cover screen | the RtGCNFS drive-error callback | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x8032D444 | caller: disc-error / cover screen | fn_8032D444 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8032D4CC | caller: disc-error / cover screen | fn_8032D4CC | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8032D760 | caller: disc-error / cover screen | fn_8032D760 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8032D7CC | caller: disc-error / cover screen | fn_8032D7CC | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8032DB70 | caller: disc-error / cover screen | fn_8032DB70 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8032DBB4 | caller: disc-error / cover screen | fn_8032DBB4 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8032DC20 | caller: disc-error / cover screen | fn_8032DC20 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8032DCA4 | caller: disc-error / cover screen | fn_8032DCA4 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8032DD28 | caller: disc-error / cover screen | fn_8032DD28 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8032DDAC | caller: disc-error / cover screen | fn_8032DDAC | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8032DE30 | caller: disc-error / cover screen | fn_8032DE30 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8032DE9C | caller: disc-error / cover screen | fn_8032DE9C | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8032E038 | caller: disc-error / cover screen | fn_8032E038 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8032E10C | caller: disc-error / cover screen | fn_8032E10C | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8032E200 | caller: disc-error / cover screen | fn_8032E200 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8032E254 | caller: disc-error / cover screen | fn_8032E254 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8032E288 | caller: disc-error / cover screen | fn_8032E288 | EMITTED | KEPT | translated, makes no DVD call |
| 0x80371768 | OS: DI configuration | __OSGetDIConfig | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x80373A00 | OS: reboot from disc | fn_80373A00 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x80373A28 | OS: reboot from disc | fn_80373A28 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x80373A3C | OS: reboot from disc | fn_80373A3C | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x80373AA8 | OS: reboot from disc | FEAudio::ResetRandomVoiceToggleSFX(void) | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x80373AB4 | OS: reboot from disc | fn_80373AB4 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x80373AF4 | OS: reboot from disc | fn_80373AF4 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x80373BB8 | OS: reboot from disc | fn_80373BB8 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x80373E78 | OS: reboot from disc | fn_80373E78 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x803798F8 | DVD SDK library | __DVDInitWA | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x80379938 | DVD SDK library | fn_80379938 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x80379C28 | DVD SDK library | fn_80379C28 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x80379CA8 | DVD SDK library | fn_80379CA8 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x80379D0C | DVD SDK library | Read | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x80379E1C | DVD SDK library | SeekTwiceBeforeRead | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x80379E9C | DVD SDK library | DVDLowRead | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037A134 | DVD SDK library | DVDLowSeek | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037A1C8 | DVD SDK library | DVDLowWaitCoverClose | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037A1F4 | DVD SDK library | DVDLowReadDiskID | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037A298 | DVD SDK library | DVDLowStopMotor | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037A324 | DVD SDK library | DVDLowStopMotor | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037A3B0 | DVD SDK library | DVDLowInquiry | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037A44C | DVD SDK library | DVDLowAudioStream | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037A4E4 | DVD SDK library | DVDLowRequestAudioStatus | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037A570 | DVD SDK library | DVDLowAudioBufferConfig | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037A60C | DVD SDK library | DVDLowReset | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037A6C8 | DVD SDK library | DVDLowBreak | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037A6DC | DVD SDK library | DVDLowClearCallback | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037A6F8 | DVD SDK library | __DVDLowSetWAType | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037A73C | DVD SDK library | __DVDLowTestAlarm | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037A774 | DVD SDK library | __DVDFSInit | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037A7AC | DVD SDK library | DVDConvertPathToEntrynum | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037AAA0 | DVD SDK library | DVDOpen | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037AB68 | DVD SDK library | DVDClose | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037AB8C | DVD SDK library | fn_8037AB8C | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037ACEC | DVD SDK library | fn_8037ACEC | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037AE40 | DVD SDK library | fn_8037AE40 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037AF04 | DVD SDK library | DVDReadAsyncPrio | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037AFC4 | DVD SDK library | cbForReadAsync | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037AFF4 | DVD SDK library | DVDReadPrio | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037B10C | DVD SDK library | cbForCancelSync | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037B130 | DVD SDK library | fn_8037B130 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037B1F0 | DVD SDK library | fn_8037B1F0 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037B294 | DVD SDK library | DVDGetTransferredSize | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037B300 | DVD SDK library | DVD default no-op callback | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037B304 | DVD SDK library | DVDInit | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037B3DC | DVD SDK library | fn_8037B3DC | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037B3F0 | DVD SDK library | fn_8037B3F0 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037B47C | DVD SDK library | fn_8037B47C | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037B4F0 | DVD SDK library | fn_8037B4F0 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037B59C | DVD SDK library | stateTimeout | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037B5D0 | DVD SDK library | stateGettingError | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037B5F8 | DVD SDK library | CategorizeError | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037B6AC | DVD SDK library | fn_8037B6AC | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037B91C | DVD SDK library | fn_8037B91C | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037B978 | DVD SDK library | fn_8037B978 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037B9EC | DVD SDK library | stateGettingError | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037BA14 | DVD SDK library | fn_8037BA14 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037BB54 | DVD SDK library | stateCheckID | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037BC34 | DVD SDK library | stateCheckID3 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037BC68 | DVD SDK library | stateCheckID3 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037BC9C | DVD SDK library | fn_8037BC9C | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037BD04 | DVD SDK library | stateCheckID2 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037BD3C | DVD SDK library | fn_8037BD3C | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037BE44 | DVD SDK library | fn_8037BE44 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037BF1C | DVD SDK library | fn_8037BF1C | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C008 | DVD SDK library | fn_8037C008 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C044 | DVD SDK library | fn_8037C044 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C118 | DVD SDK library | stateCoverClosed_CMD | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C148 | DVD SDK library | fn_8037C148 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C1AC | DVD SDK library | stateGettingError | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C1D4 | DVD SDK library | fn_8037C1D4 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C1E8 | DVD SDK library | fn_8037C1E8 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C2C0 | DVD SDK library | fn_8037C2C0 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C5A8 | DVD SDK library | fn_8037C5A8 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C5E8 | DVD SDK library | fn_8037C5E8 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C614 | DVD SDK library | fn_8037C614 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C6B4 | DVD SDK library | fn_8037C6B4 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C6D8 | DVD SDK library | fn_8037C6D8 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C6E8 | DVD SDK library | fn_8037C6E8 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C6F8 | DVD SDK library | fn_8037C6F8 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C75C | DVD SDK library | fn_8037C75C | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C788 | DVD SDK library | fn_8037C788 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C7BC | DVD SDK library | fn_8037C7BC | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C7E0 | DVD SDK library | fn_8037C7E0 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C804 | DVD SDK library | fn_8037C804 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C828 | DVD SDK library | fn_8037C828 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C84C | DVD SDK library | fn_8037C84C | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C874 | DVD SDK library | fn_8037C874 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C8A0 | DVD SDK library | fn_8037C8A0 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C8C0 | DVD SDK library | fn_8037C8C0 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C8E8 | DVD SDK library | fn_8037C8E8 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037C8F8 | DVD SDK library | fn_8037C8F8 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037CF40 | DVD SDK library | DVDReadAbsAsyncPrio | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037D01C | DVD SDK library | DVDReadAbsAsyncForBS | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037D0EC | DVD SDK library | DVDReadDiskID | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037D1C0 | DVD SDK library | DVDCancelStreamAsync | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037D27C | DVD SDK library | DVDInquiryAsync | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037D34C | DVD SDK library | DVDReset | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037D390 | DVD SDK library | DVDGetCommandBlockStatus | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037D3DC | DVD SDK library | DVDGetDriveStatus | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037D488 | DVD SDK library | DVDSetAutoInvalidation | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037D498 | DVD SDK library | DVDResume | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037D4E8 | DVD SDK library | DVDCancelAsync | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037D538 | DVD SDK library | fn_8037D538 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037D554 | DVD SDK library | fn_8037D554 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037D558 | DVD SDK library | fn_8037D558 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037D59C | DVD SDK library | fn_8037D59C | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037D5E4 | DVD SDK library | fn_8037D5E4 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037D5E8 | DVD SDK library | fn_8037D5E8 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037D634 | DVD SDK library | fn_8037D634 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037D664 | DVD SDK library | fn_8037D664 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037D73C | DVD SDK library | fn_8037D73C | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037D764 | DVD SDK library | DVDCancel | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037D810 | DVD SDK library | cbForCancelSync | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037D834 | DVD SDK library | DVDGetCurrentDiskID | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037D83C | DVD SDK library | DVDCheckDisk | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037D8CC | DVD SDK library | fn_8037D8CC | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037D8D4 | DVD SDK library | fn_8037D8D4 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037D8DC | DVD SDK library | fn_8037D8DC | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037D934 | DVD SDK library | __DVDPrepareResetAsync | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037DA50 | DVD SDK library | __DVDTestAlarm | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037DA88 | DVD SDK library | __DVDClearWaitingQueue | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037DAC0 | DVD SDK library | __DVDPushWaitingQueue | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037DB28 | DVD SDK library | __DVDPopWaitingQueue | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037DBC8 | DVD SDK library | __DVDCheckWaitingQueue | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037DC20 | DVD SDK library | __DVDDequeueWaitingQueue | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037DC80 | DVD SDK library | ErrorCode2Num | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037DD9C | DVD SDK library | __DVDStoreErrorCode | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037DE18 | DVD SDK library | DVDCompareDiskID | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037DF10 | DVD SDK library | fn_8037DF10 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037DF9C | DVD SDK library | DVDSetAutoFatalMessaging | OWNER | REPLACED | refusing owner (thunk stops the run); its former callers read through NativeFileApi::device_read |
| 0x8037E00C | DVD SDK library | __DVDPrintFatalMessage | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037E03C | DVD SDK library | cb | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037E114 | DVD SDK library | __fstLoad | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037E27C | DVD SDK library | fn_8037E27C | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x8037E290 | DVD SDK library | fn_8037E290 | PRUNED | REMOVED | no translated body: no live caller (pruned by the generator) |
| 0x803CDA00 | caller: CRI gcCi device | fn_803CDA00 | EMITTED | KEPT | translated, makes no DVD call |
| 0x803CDA0C | caller: CRI gcCi device | fn_803CDA0C | EMITTED | KEPT | translated, makes no DVD call |
| 0x803CDA20 | caller: CRI gcCi device | fn_803CDA20 | EMITTED | KEPT | translated, makes no DVD call |
| 0x803CDAD8 | caller: CRI gcCi device | fn_803CDAD8 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x803CDADC | caller: CRI gcCi device | gcCi GetNumTr | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x803CDB3C | caller: CRI gcCi device | gcCi SetSctLen | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x803CDB80 | caller: CRI gcCi device | fn_803CDB80 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x803CDBD0 | caller: CRI gcCi device | fn_803CDBD0 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x803CDC20 | caller: CRI gcCi device | gcCi GetSctLen | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x803CDC80 | caller: CRI gcCi device | gcCi GetStat | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x803CDCE4 | caller: CRI gcCi device | gcCi StopTr | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x803CDD2C | caller: CRI gcCi device | fn_803CDD2C | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x803CDD98 | caller: CRI gcCi device | fn_803CDD98 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x803CDE2C | caller: CRI gcCi device | fn_803CDE2C | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x803CDE84 | caller: CRI gcCi device | gcCi ReqRd | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x803CE2AC | caller: CRI gcCi device | gcCi Tell | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x803CE30C | caller: CRI gcCi device | gcCi Seek | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x803CE3D8 | caller: CRI gcCi device | gcCi Close | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x803CE428 | caller: CRI gcCi device | fn_803CE428 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x803CE490 | caller: CRI gcCi device | fn_803CE490 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x803CE524 | caller: CRI gcCi device | fn_803CE524 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x803CE59C | caller: CRI gcCi device | gcCi Open | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x803CE7AC | caller: CRI gcCi device | gcCi GetFileSize | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x803CE910 | caller: CRI gcCi device | gcCi EntryErrFunc | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x803CE924 | caller: CRI gcCi device | gcCi ExecServer | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x803CEA9C | caller: CRI gcCi device | gcCi_GetInterface | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x8047B818 | caller: RenderWare RtGCNFS device | fn_8047B818 | EMITTED | KEPT | translated, makes no DVD call |
| 0x8047B844 | caller: RenderWare RtGCNFS device | fn_8047B844 | EMITTED | KEPT | translated, makes no DVD call |
| 0x8047B864 | caller: RenderWare RtGCNFS device | fn_8047B864 | EMITTED | KEPT | translated, makes no DVD call |
| 0x8047B874 | caller: RenderWare RtGCNFS device | RtGCNFS open | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x8047B8C8 | caller: RenderWare RtGCNFS device | fn_8047B8C8 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047B988 | caller: RenderWare RtGCNFS device | RtGCNFS close | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x8047B9C0 | caller: RenderWare RtGCNFS device | fn_8047B9C0 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047B9C8 | caller: RenderWare RtGCNFS device | fn_8047B9C8 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047BA6C | caller: RenderWare RtGCNFS device | fn_8047BA6C | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047BAA0 | caller: RenderWare RtGCNFS device | fn_8047BAA0 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047BAA4 | caller: RenderWare RtGCNFS device | fn_8047BAA4 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047BAD4 | caller: RenderWare RtGCNFS device | fn_8047BAD4 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047BAD8 | caller: RenderWare RtGCNFS device | fn_8047BAD8 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047BB08 | caller: RenderWare RtGCNFS device | fn_8047BB08 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047BB0C | caller: RenderWare RtGCNFS device | fn_8047BB0C | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047BB3C | caller: RenderWare RtGCNFS device | fn_8047BB3C | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047BB40 | caller: RenderWare RtGCNFS device | fn_8047BB40 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047BB74 | caller: RenderWare RtGCNFS device | fn_8047BB74 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047BB78 | caller: RenderWare RtGCNFS device | fn_8047BB78 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047BBD4 | caller: RenderWare RtGCNFS device | fn_8047BBD4 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047BBF8 | caller: RenderWare RtGCNFS device | fn_8047BBF8 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047BBFC | caller: RenderWare RtGCNFS device | fn_8047BBFC | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047BC60 | caller: RenderWare RtGCNFS device | RtGCNFS read | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x8047BE50 | caller: RenderWare RtGCNFS device | fn_8047BE50 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047C0A0 | caller: RenderWare RtGCNFS device | fn_8047C0A0 | EMITTED | KEPT | translated, makes no DVD call |
| 0x8047C1A4 | caller: RenderWare RtGCNFS device | RtGCNFS sync | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x8047C1E8 | caller: RenderWare RtGCNFS device | fn_8047C1E8 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047C214 | caller: RenderWare RtGCNFS device | fn_8047C214 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047C218 | caller: RenderWare RtGCNFS device | fn_8047C218 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047C244 | caller: RenderWare RtGCNFS device | fn_8047C244 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047C248 | caller: RenderWare RtGCNFS device | fn_8047C248 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047C270 | caller: RenderWare RtGCNFS device | fn_8047C270 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047C274 | caller: RenderWare RtGCNFS device | fn_8047C274 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047C2A0 | caller: RenderWare RtGCNFS device | fn_8047C2A0 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047C2A4 | caller: RenderWare RtGCNFS device | fn_8047C2A4 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047C2D0 | caller: RenderWare RtGCNFS device | fn_8047C2D0 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047C2D4 | caller: RenderWare RtGCNFS device | fn_8047C2D4 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047C350 | caller: RenderWare RtGCNFS device | fn_8047C350 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047C35C | caller: RenderWare RtGCNFS device | fn_8047C35C | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047C368 | caller: RenderWare RtGCNFS device | fn_8047C368 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047C374 | caller: RenderWare RtGCNFS device | fn_8047C374 | PRUNED | REMOVED | pruned: its only callers are native owners or lowered sites |
| 0x8047C3D4 | caller: RenderWare RtGCNFS device | RtGCNFS abort | OWNER | REPLACED | native owner at the caller boundary (no DVD call) |
| 0x8047C3FC | caller: RenderWare RtGCNFS device | fn_8047C3FC | EMITTED | KEPT | translated, makes no DVD call |
| 0x8047C43C | caller: RenderWare RtGCNFS device | cPlayer::PostPhysicsUpdate(void) | EMITTED | KEPT | translated, makes no DVD call |
| 0x8047C45C | caller: RenderWare RtGCNFS device | fn_8047C45C | EMITTED | KEPT | translated, makes no DVD call |
| 0x8047C4B8 | caller: RenderWare RtGCNFS device | fn_8047C4B8 | EMITTED | KEPT | translated, makes no DVD call |
