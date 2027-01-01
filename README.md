# Filesystem-GFS2

## Offline engineering handbook

The [GFS2 handbook](docs/GFS2.pdf) explores **Resource groups and clustered ownership**. Its 39 pages include a worked image, annotated source, field tables, I/O traces, recovery exercises and a linked index.

The lab pins the provider source at [edc0415fd9b2](https://github.com/Infiltrator-Projects/Filesystem-GFS2/tree/edc0415fd9b29189f548ee610a4cee0e86d6d3bc). It exercises the stated geometry. The project’s qualification limits still apply.

Save the original PDF and extract the attached `workshop.zip`. With the Linux development tools listed in the lab, run these commands from the checkout root using a fresh study directory.

```sh
mkdir study
pdfdetach -save 1 -o study/workshop.zip docs/GFS2.pdf
cd study
unzip -q workshop.zip
sh run.sh
python3 construct.py empty
python3 construct.py example
cmp example.img specimen.img
```

The Python constructors use the recorded sector placements for this example. The separate compiled exercise calculates the layout through the formatter. Both work on new regular files without network access. See `START.txt` and `ORIGIN` in the attachment for prerequisites and source revisions.

## Mandatory original operating-system compatibility

**Modern implementation; original filesystem behaviour; complete native compatibility.** This is a binding engineering requirement for this provider, not a claim that qualification is already complete.

- The authoritative target is the original on-disk format and the original operating system(s) for each supported historical version and variant. Use original specifications, manuals, reference implementations and observed original-system behaviour; a modern driver or utility is an independent oracle, not a substitute for the original system.
- Media created or modified by the Common V2 provider must be recognised and usable by the original system, and original-system media must be usable by the provider. Verify bidirectional creation, reading, writing, modification, remounting and native checking/repair wherever applicable. For non-file formats, apply the equivalent native lifecycle and semantics.
- Preserve native signatures, structures, allocation rules, metadata, names, limits, feature flags, ordering, recovery semantics and variant boundaries. Implement every applicable original feature; do not invent unsupported features or silently substitute another format. Default to the original-compatible profile; later legitimate native variants must be explicitly selected where necessary.
- Better algorithms, caching, memory management, indexing, allocation and defragmentation are encouraged only when their externally observable behaviour and resulting media remain fully compatible. No private on-disk journals, reserved-field markers, proprietary extensions or modernised format semantics. Do not consume reserved space contrary to original rules.
- The production implementation remains the canonical Common V2 shared object; no kernel VFS/FUSE, external formatter or alternate production engine may substitute for it. External implementations may be used as independent test oracles only.
- Qualification must include original-system interoperability on genuine hardware or an authentic original OS running in emulation/virtualisation, including both media origins, native limits and variants, and applicable native recovery/maintenance. Record OS/version, exact source revision, geometry, operations, evidence and limitations. Modern-tool exchange, internal tests, packaging, and publication are separate evidence; none alone establishes original-system parity. Never weaken tests or report unsupported operations as successful.
- Treat any discovered incompatibility as a defect, even after a stable release. Keep implementation completion, original-system interoperability and release status distinct; explicitly record unverified scope and do not claim full compatibility before it is demonstrated.


Read-only BOOT sessions can open a stable, clean image without requesting the writer’s exclusive lock. All updates still require exclusive access and durable writes. A shared read-only session does not coordinate with an external writer.

## Offline support

The Common V2 provider uses only host callbacks. The published module requires no external runtime libraries. The existing read-only path handles stable lock_nolock images with a single clean journal, stuffed directories, ordinary file trees and sparse reads on 512–4096 byte filesystem blocks.

The writable profile uses native GFS2 1802/1900, one resource group and one 8 MiB journal. It accepts 64 MiB–2 GiB media aligned to 4096 bytes, a 4096-byte block, regular files in a stuffed root directory and printable ASCII names up to 255 bytes excluding slash and dot components. Two-level file trees share indirect pages across the resource group. Capacity depends on free space, the root directory, 64 physical runs per file, and the available pointer and journal blocks. The formatter writes the native master directory, per-node files, quota, inum, rindex, statfs and journal structures. Updates require an exclusive durable host. Allocation searches leave the low address range available for system structures and indirect blocks. Full-volume relocation needs spare space for new copies and any requested growth gap.

Create, rename, remove, write and truncate use new data blocks. The native log descriptor and metadata images reach stable storage before publication of a journal head. Home metadata and the clean head follow in that order. Interrupted mounted sessions must be closed. On reopen, recovery validates every target against a regenerated resource map and namespace before replaying a pending transaction. A read-only host cannot replay a dirty log. A writer refuses foreign geometries, unsupported layouts and unrecognised transactions.

## Verification and remaining scope

Run `make check` with the pinned Common headers. The [interoperability workflow](https://github.com/Infiltrator-Projects/Filesystem-GFS2/actions/runs/52209516696) uses disposable files for independent mkfs.gfs2 input, fsck.gfs2 inspection and kernel mounts of clean and interrupted copies. It compares a 16,515,075-byte file and the neighbouring file after replay. The separate media job exercises the packaged module with the Defragmenter consumer. These utilities and kernel mounts are confined to tests.

Boot, live clustered locking, multi-journal replay, extended-hash directories, unrestricted foreign-volume updates and general repair are outside this profile. The technical manual documents the earlier reader baseline. Use the current source and CI results for writable capability and package status.

## Offline Linux exchange

The hosted module can edit clean, exclusively held 4 KiB lock_nolock volumes with one 8 MiB journal after Linux has changed the file layout. It reads the resource index, locates journal0 through the master directory and verifies the ownership of allocated blocks. The root must contain only single-link regular files owned by UID and GID zero, with inline data or direct block pointers. Each file is limited to 483 data blocks. Extended attributes, clustered volumes and extended-hash directories remain unsupported.

Metadata updates use the volume's own log and require durable barriers. If the write fails, close the session. An interrupted transaction on this layout needs native journal recovery before another offline edit. The formatter's relocation and recovery profile is unchanged.

## References

- [Technical reference PDF](docs/GFS2.pdf)
- [Technical reference source](docs/GFS2-TECHNICAL-REFERENCE.md)
- [Qualification and migration](MIGRATION_STATUS.md)
- [Original native design](native/filesystems/gfs2/DESIGN.md)
- [Pinned central format source](https://github.com/Infiltrator-Projects/Filesystems/tree/101026021d9088d80b7f0f472d9061f0e2c688a3/native/filesystems/gfs2)
- [Common V2 ABI](https://github.com/Infiltrator-Projects/Libraries)
- [Project philosophy](docs/PHILOSOPHY.md)

New implementation code is GPL-3.0-or-later. Historical source and evidence retain their original notices and licensing.
