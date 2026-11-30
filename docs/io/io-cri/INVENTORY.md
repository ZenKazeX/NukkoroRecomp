# io-cri inventory: every guest function in scope

Status: **REPLACED** (a native owner serves every call), **REMOVED** (no body in the image), **STILL GUEST** (translated original, with the reason), **OUT OF SCOPE**. Rows from `distance-streaming-re\08-async-io-cri-dvd\functions.tsv` (groups CRI_GCCI, CRI_CVFS, CRI_ADXF, CRI_ADXSTM, CRI_ADXGC, CRI_MWSFD) plus the gcCi helpers of `docs/distance-streaming/asyncio/INVENTORY.md`, ADXT_StartAfs and Voice_LoadArchive.

| address | function | group | status | how / why |
|---|---|---|---|---|
| 0x801D844C | Voice_LoadArchive | SNDGAME | STILL GUEST | game code; its ADXF_GetPtStat loop is a progress wait point (no host spin); pass count kept (README 2.4) |
| 0x803C08D0 | ADXSTM_SetSj | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C0960 | ADXSTM_SetPause | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C0968 | ADXSTM_SetReqRdSize | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C0974 | ADXSTM_SetBufSize | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C0984 | fn_803BF934 | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C09A4 | ADXSTM_ExecServer | CRI_ADXSTM | STILL GUEST | the stream server: per fs pass open / seek / ReqRd into the SJ ring / complete; its bytes come from gcCi on the engine (read-ahead). Native rewrite = CRI_SERVERS step 4, needs frame-exact stack writes and the SVM continuation design (README 7) |
| 0x803C0A20 | ADXSTMF_ExecHndl | CRI_ADXSTM | STILL GUEST | the stream server: per fs pass open / seek / ReqRd into the SJ ring / complete; its bytes come from gcCi on the engine (read-ahead). Native rewrite = CRI_SERVERS step 4, needs frame-exact stack writes and the SVM continuation design (README 7) |
| 0x803C0C24 | adxstmf_stat_exec | CRI_ADXSTM | STILL GUEST | the stream server: per fs pass open / seek / ReqRd into the SJ ring / complete; its bytes come from gcCi on the engine (read-ahead). Native rewrite = CRI_SERVERS step 4, needs frame-exact stack writes and the SVM continuation design (README 7) |
| 0x803C1040 | ADXSTM_SetEos | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C105C | ADXSTM_EntryEosFunc | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C1068 | ADXSTM_Stop | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C112C | ADXSTM_StopNw | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C119C | ADXSTM_Start2 | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C1224 | ADXSTM_Start | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C12A8 | ADXSTM_Tell | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C12C4 | ADXSTM_Seek | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C12E4 | ADXSTM_GetStat | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C12F0 | ADXSTM_ReleaseFile | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C1434 | ADXSTM_ReleaseFileNw | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C14C8 | ADXSTM_BindFile | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C1538 | ADXSTM_BindFileNw | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C1598 | adxstm_Destroy | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C1794 | ADXSTM_Destroy | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C17B4 | adxstm_Create | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C1A28 | ADXSTM_Create | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C1A48 | ADXSTM_Finish | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C1A90 | ADXSTM_Init | CRI_ADXSTM | STILL GUEST | ADXSTM handle bookkeeping (create / bind / start / stop / release / setters); no I/O |
| 0x803C3E40 | ADXT_StartAfs | CRI_ADXT | STILL GUEST + observer | an observer reads its (partition, file) and makes the AFS entry resident (engine, Demand); then the original runs |
| 0x803C5750 | ADXGC_SetupDvdFs | CRI_ADXGC | STILL GUEST | registers the memory device and gcCi with cvFs (gcCi native), read mode 0 |
| 0x803C61D0 | ADXF_Finish | CRI_ADXF | STILL GUEST | ADXF file / AFS logic over ADXSTM; no I/O of its own |
| 0x803C6274 | ADXF_Init | CRI_ADXF | STILL GUEST | ADXF file / AFS logic over ADXSTM; no I/O of its own |
| 0x803C6328 | ADXF_Ocbi | CRI_ADXF | STILL GUEST | ADXF file / AFS logic over ADXSTM; no I/O of its own |
| 0x803C6348 | adxf_GetFnameRangeEx | CRI_ADXF | STILL GUEST + native mirror | the game still calls the original; NativeCriFileDevice::afs_range reads the same answer (read-only) for the engine at ADXT_StartAfs; proven: native_cri_afs_tests (3,016 queries, 3 killed controls) |
| 0x803C65D8 | ADXF_GetFnameRangeEx | CRI_ADXF | STILL GUEST | ADXF file / AFS logic over ADXSTM; no I/O of its own |
| 0x803C6640 | ADXF_ExecServer | CRI_ADXF | STILL GUEST | ADXF file / AFS logic over ADXSTM; no I/O of its own |
| 0x803C67D8 | adxf_ReadNw32 | CRI_ADXF | STILL GUEST | ADXF file / AFS logic over ADXSTM; no I/O of its own |
| 0x803C6AB4 | adxf_CloseAll | CRI_ADXF | STILL GUEST | ADXF file / AFS logic over ADXSTM; no I/O of its own |
| 0x803C6B10 | ADXF_CloseAll | CRI_ADXF | STILL GUEST | ADXF file / AFS logic over ADXSTM; no I/O of its own |
| 0x803C6B38 | adxf_Close | CRI_ADXF | STILL GUEST | ADXF file / AFS logic over ADXSTM; no I/O of its own |
| 0x803C6E14 | adxf_OpenAfs | CRI_ADXF | STILL GUEST | ADXF file / AFS logic over ADXSTM; no I/O of its own |
| 0x803C70C4 | adxf_OpenRange | CRI_ADXF | STILL GUEST | ADXF file / AFS logic over ADXSTM; no I/O of its own |
| 0x803C7304 | adxf_GetPtStat | CRI_ADXF | STILL GUEST | voice TOC load (one sector per step through ADXSTM); its pass count is game time (README 2.4); the archive's first window is resident at its open (engine, Demand) |
| 0x803C7770 | ADXF_GetPtStat | CRI_ADXF | STILL GUEST | voice TOC load (one sector per step through ADXSTM); its pass count is game time (README 2.4); the archive's first window is resident at its open (engine, Demand) |
| 0x803C77B0 | adxf_CloseLdptnwHn | CRI_ADXF | STILL GUEST | voice TOC load (one sector per step through ADXSTM); its pass count is game time (README 2.4); the archive's first window is resident at its open (engine, Demand) |
| 0x803C77F8 | adxf_LoadPtBothNw | CRI_ADXF | STILL GUEST | voice TOC load (one sector per step through ADXSTM); its pass count is game time (README 2.4); the archive's first window is resident at its open (engine, Demand) |
| 0x803C7B40 | ADXF_LoadPartitionNw | CRI_ADXF | STILL GUEST | voice TOC load (one sector per step through ADXSTM); its pass count is game time (README 2.4); the archive's first window is resident at its open (engine, Demand) |
| 0x803C7BE8 | cvFsEntryErrFunc | CRI_CVFS | STILL GUEST | cvFs device table: dispatch through the device interface (gcCi native); no I/O of its own, no DVD model. Stack-exact native rewrite not done (README 7) |
| 0x803C7C1C | cvFsGetFileSize | CRI_CVFS | STILL GUEST | cvFs device table: dispatch through the device interface (gcCi native); no I/O of its own, no DVD model. Stack-exact native rewrite not done (README 7) |
| 0x803C80C0 | cvFsGetStat | CRI_CVFS | STILL GUEST | cvFs device table: dispatch through the device interface (gcCi native); no I/O of its own, no DVD model. Stack-exact native rewrite not done (README 7) |
| 0x803C8180 | cvFsExecServer | CRI_CVFS | STILL GUEST | cvFs device table: dispatch through the device interface (gcCi native); no I/O of its own, no DVD model. Stack-exact native rewrite not done (README 7) |
| 0x803C81E8 | cvFsStopTr | CRI_CVFS | STILL GUEST | cvFs device table: dispatch through the device interface (gcCi native); no I/O of its own, no DVD model. Stack-exact native rewrite not done (README 7) |
| 0x803C8290 | cvFsReqRd | CRI_CVFS | STILL GUEST | cvFs device table: dispatch through the device interface (gcCi native); no I/O of its own, no DVD model. Stack-exact native rewrite not done (README 7) |
| 0x803C8350 | cvFsSeek | CRI_CVFS | STILL GUEST | cvFs device table: dispatch through the device interface (gcCi native); no I/O of its own, no DVD model. Stack-exact native rewrite not done (README 7) |
| 0x803C8410 | cvFsTell | CRI_CVFS | STILL GUEST | cvFs device table: dispatch through the device interface (gcCi native); no I/O of its own, no DVD model. Stack-exact native rewrite not done (README 7) |
| 0x803C84D0 | cvFsClose | CRI_CVFS | STILL GUEST | cvFs device table: dispatch through the device interface (gcCi native); no I/O of its own, no DVD model. Stack-exact native rewrite not done (README 7) |
| 0x803C858C | cvFsOpen | CRI_CVFS | STILL GUEST | cvFs device table: dispatch through the device interface (gcCi native); no I/O of its own, no DVD model. Stack-exact native rewrite not done (README 7) |
| 0x803C8BF0 | cvFsSetDefDev | CRI_CVFS | STILL GUEST | cvFs device table: dispatch through the device interface (gcCi native); no I/O of its own, no DVD model. Stack-exact native rewrite not done (README 7) |
| 0x803C8D24 | cvFsAddDev | CRI_CVFS | STILL GUEST | cvFs device table: dispatch through the device interface (gcCi native); no I/O of its own, no DVD model. Stack-exact native rewrite not done (README 7) |
| 0x803CDA00 | fn_803CDA00 (memory device) | CRI_GCCI | STILL GUEST | the cvFs memory device (no file I/O) |
| 0x803CDA0C | memory device GetInterface | CRI_GCCI | STILL GUEST | the cvFs memory device (no file I/O) |
| 0x803CDA20 | fn_803CDA20 (memory device) | CRI_GCCI | STILL GUEST | the cvFs memory device (no file I/O) |
| 0x803CDAD8 | gcci_rd_cbfn | CRI_GCCI | REMOVED | pruned (base 11abaf1): the async-read callback; its only caller is the native ReqRd |
| 0x803CDADC | gcCiGetNumTr | CRI_GCCI | REPLACED | native owner (native_cri_file_device.cpp); reads on the I/O engine (host stream, read-ahead, cancel at close); proven: native_cri_file_device_tests (original words + dvd_oracle_fixture, engine off and on) |
| 0x803CDB3C | gcCiSetSctLen | CRI_GCCI | REPLACED | native owner (native_cri_file_device.cpp); reads on the I/O engine (host stream, read-ahead, cancel at close); proven: native_cri_file_device_tests (original words + dvd_oracle_fixture, engine off and on) |
| 0x803CDB80 | fn_803CDB80 (gcCi helper) | CRI_GCCI | REMOVED | pruned (base 11abaf1): only the replaced gcCi bodies called it |
| 0x803CDBD0 | fn_803CDBD0 (gcCi helper) | CRI_GCCI | REMOVED | pruned (base 11abaf1): only the replaced gcCi bodies called it |
| 0x803CDC20 | gcCiGetSctLen | CRI_GCCI | REPLACED | native owner (native_cri_file_device.cpp); reads on the I/O engine (host stream, read-ahead, cancel at close); proven: native_cri_file_device_tests (original words + dvd_oracle_fixture, engine off and on) |
| 0x803CDC80 | gcCiGetStat | CRI_GCCI | REPLACED | native owner (native_cri_file_device.cpp); reads on the I/O engine (host stream, read-ahead, cancel at close); proven: native_cri_file_device_tests (original words + dvd_oracle_fixture, engine off and on) |
| 0x803CDCE4 | gcCiStopTr | CRI_GCCI | REPLACED | native owner (native_cri_file_device.cpp); reads on the I/O engine (host stream, read-ahead, cancel at close); proven: native_cri_file_device_tests (original words + dvd_oracle_fixture, engine off and on) |
| 0x803CDD2C | fn_803CDD2C (gcCi helper) | CRI_GCCI | REMOVED | pruned (base 11abaf1): only the replaced gcCi bodies called it |
| 0x803CDD98 | fn_803CDD98 (gcCi helper) | CRI_GCCI | REMOVED | pruned (base 11abaf1): only the replaced gcCi bodies called it |
| 0x803CDE2C | fn_803CDE2C (gcCi helper) | CRI_GCCI | REMOVED | pruned (base 11abaf1): only the replaced gcCi bodies called it |
| 0x803CDE84 | gcCiReqRd | CRI_GCCI | REPLACED | native owner (native_cri_file_device.cpp); reads on the I/O engine (host stream, read-ahead, cancel at close); proven: native_cri_file_device_tests (original words + dvd_oracle_fixture, engine off and on) |
| 0x803CE2AC | gcCiTell | CRI_GCCI | REPLACED | native owner (native_cri_file_device.cpp); reads on the I/O engine (host stream, read-ahead, cancel at close); proven: native_cri_file_device_tests (original words + dvd_oracle_fixture, engine off and on) |
| 0x803CE30C | gcCiSeek | CRI_GCCI | REPLACED | native owner (native_cri_file_device.cpp); reads on the I/O engine (host stream, read-ahead, cancel at close); proven: native_cri_file_device_tests (original words + dvd_oracle_fixture, engine off and on) |
| 0x803CE3D8 | gcCiClose | CRI_GCCI | REPLACED | native owner (native_cri_file_device.cpp); reads on the I/O engine (host stream, read-ahead, cancel at close); proven: native_cri_file_device_tests (original words + dvd_oracle_fixture, engine off and on) |
| 0x803CE428 | fn_803CE428 (gcCi helper) | CRI_GCCI | REMOVED | pruned (base 11abaf1): only the replaced gcCi bodies called it |
| 0x803CE490 | fn_803CE490 (gcCi helper) | CRI_GCCI | REMOVED | pruned (base 11abaf1): only the replaced gcCi bodies called it |
| 0x803CE524 | fn_803CE524 (gcCi helper) | CRI_GCCI | REMOVED | pruned (base 11abaf1): only the replaced gcCi bodies called it |
| 0x803CE59C | gcCiOpen | CRI_GCCI | REPLACED | native owner (native_cri_file_device.cpp); reads on the I/O engine (host stream, read-ahead, cancel at close); proven: native_cri_file_device_tests (original words + dvd_oracle_fixture, engine off and on) |
| 0x803CE7AC | gcCiGetFileSize | CRI_GCCI | REPLACED | native owner (native_cri_file_device.cpp); reads on the I/O engine (host stream, read-ahead, cancel at close); proven: native_cri_file_device_tests (original words + dvd_oracle_fixture, engine off and on) |
| 0x803CE910 | gcCiEntryErrFunc | CRI_GCCI | REPLACED | native owner (native_cri_file_device.cpp); reads on the I/O engine (host stream, read-ahead, cancel at close); proven: native_cri_file_device_tests (original words + dvd_oracle_fixture, engine off and on) |
| 0x803CE924 | gcCiExecServer | CRI_GCCI | REPLACED | native owner (native_cri_file_device.cpp); reads on the I/O engine (host stream, read-ahead, cancel at close); proven: native_cri_file_device_tests (original words + dvd_oracle_fixture, engine off and on) |
| 0x803CEA9C | gcCi_GetInterface | CRI_GCCI | REPLACED | native owner; returns the interface table 0x80569FC8 |
| 0x803CEB08 | gcCiSetRdMode | CRI_GCCI | STILL GUEST | one store of the read-mode flag 0x8056A030 (ADXGC_SetupDvdFs passes 0); the native ReqRd reads the flag |
| 0x80404408 | MWSTM_ReqStop | CRI_MWSFD | STILL GUEST | Sofdec MWSTM: ADXSTM_StopNw / ReleaseFileNw; movie reads are ADXSTM server reads from gcCi (read-ahead on the engine) |
| 0x80404568 | MWSFSEE_StartFnameSub2 | CRI_MWSFD | STILL GUEST | Sofdec start by file name: the stream is bound later through MWSTM -> ADXSTM; bytes from gcCi on the engine |
| 0x8040456C | MWSFSEE_StartFnameSub1 | CRI_MWSFD | STILL GUEST | Sofdec start by file name: the stream is bound later through MWSTM -> ADXSTM; bytes from gcCi on the engine |
| 0x80408174 | mwSfdStartFnameSub | CRI_MWSFD | STILL GUEST | Sofdec start by file name: the stream is bound later through MWSTM -> ADXSTM; bytes from gcCi on the engine |
| 0x80408450 | mwSfdStartFname | CRI_MWSFD | STILL GUEST | Sofdec start by file name: the stream is bound later through MWSTM -> ADXSTM; bytes from gcCi on the engine |
| 0x804084D4 | mwPlyStartFname | CRI_MWSFD | STILL GUEST | Sofdec start by file name: the stream is bound later through MWSTM -> ADXSTM; bytes from gcCi on the engine |
| 0x80408B30 | MWSFSVR_DecodeServer | CRI_MWSFD | OUT OF SCOPE | Sofdec decode / server dispatch (no file I/O) |
| 0x80408C44 | MWSFSVR_IdleThrdProc | CRI_MWSFD | OUT OF SCOPE | Sofdec decode / server dispatch (no file I/O) |
| 0x80408C98 | MWSFSVR_MainThrdProc | CRI_MWSFD | OUT OF SCOPE | Sofdec decode / server dispatch (no file I/O) |
| 0x80408CEC | MWSFSVR_VsyncThrdProc | CRI_MWSFD | OUT OF SCOPE | Sofdec decode / server dispatch (no file I/O) |

Totals: STILL GUEST: 67, STILL GUEST + observer: 1, STILL GUEST + native mirror: 1, REMOVED: 9, REPLACED: 14, OUT OF SCOPE: 4 (of 96).
