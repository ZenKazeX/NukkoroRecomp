#pragma once

// nio: the port's I/O engine and virtual file system. Umbrella header; docs/io/NIO_API.md.
//
//   nio/types.h        Status, Priority, FileId, Layer
//   nio/source.h       Source (host file / memory / virtual / slice), MappedFile, OS page hints
//   nio/engine.h       Engine (IOCP / thread pool), ReadRequest, Ticket, Completion, prefetch, block cache, telemetry
//   nio/vfs.h          Vfs (base tree, extra files, packs, mod overlay, memory), Pack, open_gcm_pack
//   nio/name_policy.h  NamePolicy, NameListPolicy (the game's name list as data), VfsNamePolicy

#include "nio/engine.h"
#include "nio/name_policy.h"
#include "nio/source.h"
#include "nio/types.h"
#include "nio/vfs.h"
