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
