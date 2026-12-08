# Plain-format land sectors: the original side

`runtime/lift/assets/independent_land.h` builds a native mesh for a land sector that the disc stores as plain
RenderWare, without prepared vertex data (distance-streaming-re r4-04, target T1). That header is lifted code: it
names no address of the original program and no part of the console (`tools/lift/check_purity.py`, CTest
`lift_purity`). This note keeps what the header may not say.

## What the original does

Almost every land world on the disc carries GameCube prepared vertex data in the sector extension chunk 0x510. The
reader `0x804662B0` turns it into the sector's resource entry; the lifted renderer imports that entry
(`import_prepared_mesh`).

A world stored as plain RenderWare (the `.RP2` members; on this disc only stg0403 block 68, r4-04 noprep census)
carries no prepared data. The original GameCube driver builds the drawable data when the sector is first drawn:

| Address | Role |
|---|---|
| `0x80464FF4` | world-sector pipeline node: finds `repEntry` (sector +0x34) empty; a changed mesh serial (mesh header +0x06) makes it rebuild |
| `0x80464F60` | the node's instance callback |
| `0x8046E518` | the instancer (helper `0x8046E308`) |
| `0x804818C8` | allocates the resource entry (evictable; rebuilt on eviction or a mesh serial change) |
| `0x805E2748` | the default vertex format, set by `0x80463FFC`: F32 positions / normals / UVs, RGBA8 colours |

The instancer writes GX vertex arrays (the sector's arrays one to one, in the default vertex format) and one indexed
display list per mesh of the mesh header: `GX_TRIANGLESTRIP` (0x98) when the world flag 0x1 is set, else
`GX_TRIANGLES` (0x90). Each vertex names the mesh's index into every array.

## Evidence

The RpWorld / RpWorldSector / RpMeshHeader offsets of `independent_layout` are verified against the Ghidra
decompilation of `0x8046E518`, `0x8046E308` and `0x80464FF4`. `runtime/tests/plain_land_reference_tests.cpp` runs the
original instancer on the same memory and compares its output with the native mesh.

## What the native path leaves out

The GameCube resource arena and its LRU eviction, and the big-endian display-list encoding. The mesh is the one the
prepared-data importer would make of the instancer's output.
