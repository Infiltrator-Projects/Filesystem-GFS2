/* SPDX-License-Identifier: GPL-3.0-or-later
 * Native GFS2 recognition through Common V2. Format reference: Linux v6.12
 * include/uapi/linux/gfs2_ondisk.h and this repository's technical manual.
 * This is an original bounded reader, not a Linux VFS adapter.
 * Recognition is deliberately separate from journal and mount qualification.
 */
#include <infiltratr/filesystem_module_v2.h>
#include "filesystem_partition_provider_v2.h"

#define MAGIC UINT32_C(0x01161970)
#define SB_OFFSET UINT64_C(65536)
#define DINODE_BYTES 232u
#define FS_FORMAT 1802u
#define MULTI_FORMAT 1900u

static uint32_t be16(const uint8_t *p)
{
    return ((uint32_t)p[0] << 8) | p[1];
}
static uint32_t be32(const uint8_t *p)
{
    return (be16(p) << 16) | be16(p + 2);
}
static uint64_t be64(const uint8_t *p)
{
    return ((uint64_t)be32(p) << 32) | be32(p + 4);
}
static int header(const uint8_t *p, uint32_t type, uint32_t format)
{
    return be32(p) == MAGIC && be32(p + 4) == type &&
           be32(p + 16) == format;
}
/* Compare fixed-size, NUL-terminated lock protocol without unbounded reads. */
static int protocol(const uint8_t *p, const char *name)
{
    uint32_t i = 0;
    while (i < 64u && name[i] != '\0') {
        if (p[i] != (uint8_t)name[i]) return 0;
        ++i;
    }
    return i < 64u && p[i] == 0;
}
static int directory_inode(const IfsFsHostRuntimeV2 *host, uint32_t block,
                           uint64_t formal, uint64_t address)
{
    uint8_t inode[DINODE_BYTES];
    uint32_t height, depth, flags;
    uint64_t blocks = host->volume_bytes / block;
    int rc;
    /* Both inode numbers must agree with the authenticated superblock.
     * Division bounds the later byte multiplication without overflow. */
    if (!formal || address <= SB_OFFSET / block || address >= blocks)
        return IFS_FS_CORRUPT;
    rc = ifs_fs_host_read_bytes_v2(host, address * block, inode,
                                  (uint32_t)sizeof(inode));
    if (rc != IFS_FS_OK) return rc;
    if (!header(inode, 4u, 400u) || be64(inode + 24) != formal ||
        be64(inode + 32) != address ||
        (be32(inode + 40) & 0170000u) != 0040000u ||
        be32(inode + 52) < 2u || be32(inode + 148) < 2u ||
        !be64(inode + 64) || be64(inode + 64) > blocks ||
        be64(inode + 56) > host->volume_bytes)
        return IFS_FS_CORRUPT;
    height = be16(inode + 138);
    depth = be16(inode + 146);
    flags = be32(inode + 128);
    if (height > 10u || depth > 17u) return IFS_FS_CORRUPT;
    if (!(flags & 2u)) {
        if (height || depth || be64(inode + 56) > block - DINODE_BYTES)
            return IFS_FS_CORRUPT;
    } else if (!depth) {
        return IFS_FS_CORRUPT;
    }
    return IFS_FS_OK;
}
static int probe(const IfsFsHostRuntimeV2 *host, uint32_t *variant)
{
    uint8_t sb[512];
    uint32_t block, shift;
    uint64_t master_formal, master, root_formal, root;
    int rc;
    if (!variant || !ifs_fs_host_v2_valid(host)) return IFS_FS_INVALID;
    *variant = 0;
    if (host->volume_bytes < SB_OFFSET + sizeof(sb) ||
        host->volume_bytes % host->logical_sector_bytes)
        return IFS_FS_NOT_FOUND;
    rc = ifs_fs_host_read_bytes_v2(host, SB_OFFSET, sb, sizeof(sb));
    if (rc != IFS_FS_OK) return rc;
    if (be32(sb) != MAGIC) return IFS_FS_NOT_FOUND;
    if (!header(sb, 1u, 100u)) return IFS_FS_CORRUPT;
    if (be32(sb + 24) != FS_FORMAT || be32(sb + 28) != MULTI_FORMAT)
        return IFS_FS_UNSUPPORTED;
    block = be32(sb + 36);
    shift = be32(sb + 40);
    if (shift < 9u || shift > 12u || block != (1u << shift) ||
        host->volume_bytes % block)
        return IFS_FS_CORRUPT;
    if (!protocol(sb + 96, "lock_nolock") && !protocol(sb + 96, "lock_dlm"))
        return IFS_FS_UNSUPPORTED;
    master_formal = be64(sb + 48);
    master = be64(sb + 56);
    root_formal = be64(sb + 80);
    root = be64(sb + 88);
    if (master == root || master_formal == root_formal) return IFS_FS_CORRUPT;
    rc = directory_inode(host, block, master_formal, master);
    if (rc != IFS_FS_OK) return rc;
    rc = directory_inode(host, block, root_formal, root);
    if (rc != IFS_FS_OK) return rc;
    /* This result recognises a format; it says nothing about journal
     * cleanliness, allocation ownership, cluster fencing or mountability. */
    *variant = FS_FORMAT;
    return IFS_FS_OK;
}
#include <infiltratr/filesystem_session_v2.h>
#include "reader.h"

#include "layout.h"
#include "journal.h"
#include "exchange.h"
#include "open.h"
#include "update.h"
#include "relocate.h"
#include "filesystem_identity_v2.h"

static int identify_format_v2(const IfsFsHostRuntimeV2 *h)
{
    uint8_t b[8];
    int rc = ifs_id_read(h, 65536u, b, sizeof b);
    if (rc) return rc;
    return ifs_id_be32(b) == 0x01161970u && ifs_id_be32(b + 4) == 1u ? IFS_FS_OK : IFS_FS_NOT_FOUND;
}

static const IfsFsIdentityCoreV2 core={
    {
        .header={IFS_FS_GROUP_ABI_V2,sizeof(IfsFsIdentityCoreV2),IFS_FS_GROUP_CORE,0,IFS_FS_CORE_ALL},
        .create=create_file,.write=write_file,.truncate=truncate_file,.remove=remove_file,.rename=rename_file,
        .probe=probe,.mount=mount_volume,.unmount=unmount_volume,.stat=mounted_stat,.directory_entry=mounted_directory_entry,.read=mounted_read
    },
    IFS_FS_IDENTITY_TAG_V2, identify_format_v2
};
static const IfsFsGroupHeaderV2 *query(uint32_t id,uint32_t min,uint32_t max){
 if(min>2u||max<2u)return NULL;
 if(id==IFS_FS_GROUP_FORMAT_PROFILE)return &format_ops.header;
 if(id==IFS_FS_GROUP_ALLOCATION)return &allocation_ops.header;
 if(id==IFS_FS_GROUP_DEFRAG)return &defrag_ops.header;
 if(id==IFS_FS_GROUP_CORE)return &core.base.header;
 return id==IFS_FS_GROUP_VOLUME?&volume_ops.header:NULL;
}
static const IfsPartitionModuleV2 api = {
    {
 .abi_version=2,.structure_bytes=sizeof(IfsPartitionModuleV2),.format_id="gfs2",
    .runtime_profiles = IFS_FS_PROFILE_HOSTED | IFS_FS_PROFILE_FREESTANDING | IFS_FS_PROFILE_FIRMWARE,
 .group_mask=IFS_FS_GROUP_BIT(IFS_FS_GROUP_ALLOCATION)|IFS_FS_GROUP_BIT(IFS_FS_GROUP_FORMAT_PROFILE)|IFS_FS_GROUP_BIT(IFS_FS_GROUP_DEFRAG)|IFS_FS_GROUP_BIT(IFS_FS_GROUP_CORE)|IFS_FS_GROUP_BIT(IFS_FS_GROUP_VOLUME),.query_group=query
},
    IFS_PARTITION_PROVIDER_V2
};
__attribute__((visibility("default"))) const IfsFsModuleApiV2 *infiltrator_filesystem_api_v2(void){return &api.base;}
