/* SPDX-License-Identifier: GPL-3.0-or-later */
static atomic_flag opening=ATOMIC_FLAG_INIT;
static int conflict(int writer)
{
    int busy=0;
    ifs_fs_session_lock_v2(&sessions.guard);
    for(IfsFsSessionLinkV2 *l=sessions.head;l;l=l->next){
        Volume *v=l->volume;
        if(writer||!(v->host->capabilities&IFS_FS_HOST_READ_ONLY)){busy=1;break;}
    }
    ifs_fs_session_unlock_v2(&sessions.guard);
    return busy;
}

static int open_native(Volume *v)
{
    State *s=reserve(v,sizeof(*s));if(!s)return IFS_FS_NO_MEMORY;
    v->state=s;int rc=geometry(v,s);if(rc)return rc;
    rc=read_log(v);if(rc)return rc;
    rc=decode(v,s);if(rc)return rc;
    v->groups=1;v->verified=1;
    v->rg[0]=(Group){RG,s->first,s->end-s->first,s->length,(s->end-s->first)/4};
    v->free_blocks=s->free;
    v->root=(Ref){number(ROOT),ROOT,4};v->master=(Ref){number(MASTER),MASTER,4};
    return 0;
}
static void dispose(Volume *v)
{
    release(v,v->state);release(v,v->pending);release(v,v->plan);
    release(v,v);
}
static Volume *new_volume(const IfsFsHostRuntimeV2 *h)
{
    Volume *v=h->allocate(h->context,sizeof(*v));if(!v)return NULL;
    clear_bytes(v,sizeof(*v));ifs_fs_session_copy_host_v2(&v->runtime,h);
    v->host=&v->runtime;v->block=B;return v;
}
static int mount_volume(const IfsFsHostRuntimeV2 *h,void **out,IfsFsVolumeInfoV2 *info)
{
    if(!out||!info||info->structure_bytes<sizeof(*info)||!ifs_fs_host_v2_valid(h))
        return IFS_FS_INVALID;
    *out=NULL;
    if(atomic_flag_test_and_set(&opening))return IFS_FS_BUSY;
    int writer=!(h->capabilities&IFS_FS_HOST_READ_ONLY);
    uint32_t variant;
    int rc=conflict(writer)?IFS_FS_BUSY:probe(h,&variant);
    if(!rc){
        uint8_t sb[512];rc=ifs_fs_host_read_bytes_v2(h,SB_OFFSET,sb,sizeof(sb));
        if(!rc&&(be32(sb+36)!=B||be64(sb+56)!=MASTER||be64(sb+88)!=ROOT||
                 !protocol(sb+96,"lock_nolock"))){
            rc=mount_foreign(h,out,info);
        }else if(!rc){
            Volume *v=new_volume(h);
            if(!v)rc=IFS_FS_NO_MEMORY;
            else{
                rc=open_native(v);
                if(!rc&&v->dirty&&!writer)rc=IFS_FS_BUSY;
                if(!rc)rc=volume_query(v,info);
                if(!rc)rc=ifs_fs_session_publish_v2(&sessions,&v->session,v,out);
                if(rc){
                    /* A kernel may rewrite the journal on a volume that
                     * retains the original superblock and inode numbers.
                     * Require a separate clean journal and allocation scan
                     * for either mode. Never retry damage or an I/O failure. */
                    int retry=rc==IFS_FS_UNSUPPORTED&&!v->dirty&&!v->pending;
                    dispose(v);
                    if(retry)rc=mount_foreign(h,out,info);
                }
            }
        }
    }
    atomic_flag_clear(&opening);return rc;
}
static int format_volume(const IfsFsHostRuntimeV2 *h,uint32_t variant,const char *label,uint32_t flags)
{
    if(atomic_flag_test_and_set(&opening))return IFS_FS_BUSY;
    int rc=conflict(1)?IFS_FS_BUSY:format_impl(h,variant,label,flags);
    atomic_flag_clear(&opening);return rc;
}

static int check_impl(Volume *v,uint32_t flags,uint64_t *errors)
{
    if(!errors||flags)return IFS_FS_INVALID;
    *errors=0;
    if(v->dirty){*errors=1;return IFS_FS_CORRUPT;}
    if(!v->state){
        if(v->host->capabilities&IFS_FS_HOST_READ_ONLY)return IFS_FS_UNSUPPORTED;
        int status=ex_check(v);
        if(status==IFS_FS_CORRUPT)*errors=1;
        return status;
    }
    Volume *fresh=new_volume(v->host);if(!fresh)return IFS_FS_NO_MEMORY;
    int rc=open_native(fresh);
    if(!rc&&(fresh->seq!=v->seq||fresh->pos!=v->pos||fresh->dirty||
        !equal(fresh->state,v->state,sizeof(State))))rc=IFS_FS_CORRUPT;
    dispose(fresh);
    if(rc==IFS_FS_CORRUPT)*errors=1;
    return rc;
}
#define SESSION_CALL(name,args,call) static int name args{ \
    void *raw; int rc=ifs_fs_session_lookup_v2(&sessions,h,0,&raw); \
    if(rc)return rc; \
    Volume *v=raw;rc=(call);ifs_fs_session_return_v2(&sessions,&v->session);return rc;}
SESSION_CALL(check_volume,(void*h,uint32_t flags,uint64_t*n),check_impl(v,flags,n))

