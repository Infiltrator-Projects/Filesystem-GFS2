# GFS2 Common V2 migration

The independent engine implements the offline reader and single-journal writable profile described in [README.md](README.md). The original design and pinned central Linux v6.12.107 source remain reference material, not production backends.

## Executed development evidence

- [Initial recognition](https://github.com/Infiltrator-Projects/Filesystem-GFS2/actions/runs/46112970882): hosted, import-free, independent formatted-image and sanitizer tests passed.
- [Offline mount and root namespace](https://github.com/Infiltrator-Projects/Filesystem-GFS2/actions/runs/46113206664): exact-source hosted/import-free tests, independent clean image mount, root enumeration, unchanged media hash and sanitizer tests passed.
- [Populated namespace and corruption fixture](https://github.com/Infiltrator-Projects/Filesystem-GFS2/actions/runs/46113277248): exact-revision test workflow; verify its final conclusion before claiming its success.

## Remaining engineering

See the [native metadata log and kernel interchange tests](https://github.com/Infiltrator-Projects/Filesystem-GFS2/actions/runs/52209516696) for the bounded writable profile. Extended-hash and overflow directories, arbitrary foreign writes, multiple journals, distributed locking and physical BOOT remain open.

[v0.1.1 runtime release](https://github.com/Infiltrator-Projects/Filesystem-GFS2/releases/tag/v0.1.1) contains the portable amd64 DEB and native RUN. Publication is distinct from qualification of additional features. It does not establish any of the outstanding capabilities.

### Mounted volume lifetime

The provider copies the caller's size-versioned host descriptor and assigns each mount an opaque generation. An operation reserves its mount until its callback returns. A concurrent unmount or second operation on that mount returns `IFS_FS_BUSY`. Read-only sessions may coexist. A writer requires exclusive access to the module. Unmount removes the generation before releasing native state, so a closed handle returns `IFS_FS_INVALID` even after a new mount reuses the same memory. The Common V2 regression holds a directory read inside a host I/O callback while a second thread queries and unmounts both volumes.
