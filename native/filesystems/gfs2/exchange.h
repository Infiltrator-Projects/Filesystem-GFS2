/* SPDX-License-Identifier: GPL-3.0-or-later
 * Offline file updates on a clean, exclusively held lock_nolock device.
 * The resource index and system directory are authoritative. Reconstruct
 * ownership before each mutation, including system data and indirect pages.
 * Metadata uses one descriptor in the actual journal0 block map.
 */
typedef struct {
    Batch batch;
    unsigned maps[GROUP_MAX],limit;
    unsigned ring[JLEN],statfs,inum,quota,root,journal,local,change;
    unsigned free,dinodes,total,cursor;
    uint64_t next;
    uint8_t owners[];
} Exchange;

static uint8_t *ex_bitmap(const Volume *v,Exchange *x,unsigned group,unsigned bit)
{
    unsigned at=bit/4u,index=x->maps[group];
    if(at<B-128u)return x->batch.data[index]+128u+at;
    at-=B-128u;
    unsigned page=1u+at/(B-24u);
    if(page>=v->rg[group].length)return NULL;
    return x->batch.data[index+page]+24u+at%(B-24u);
}

static int ex_record(const Volume *v,Exchange *x,unsigned b,unsigned wanted)
{
    if(b>=x->limit||x->owners[b])return IFS_FS_CORRUPT;
    for(unsigned i=0;i<v->groups;++i){
        const Group *g=v->rg+i;
        if(b<g->first||b-g->first>=g->count)continue;
        unsigned bit=b-(unsigned)g->first;
        uint8_t *p=ex_bitmap(v,x,i,bit);
        if(!p||((*p>>(2u*(bit%4u)))&3u)!=wanted)return IFS_FS_CORRUPT;
        x->owners[b]=(uint8_t)wanted;
        return 0;
    }
    return IFS_FS_CORRUPT;
}

static int ex_owners(const Volume *v,Exchange *x,unsigned block)
{
    uint8_t p[B],ind[B];
    int rc=ex_record(v,x,block,3);if(rc)return rc;
    rc=disk_block(v,block,p);if(rc)return rc;
    if(!header(p,4u,400u)||!be64(p+24)||be64(p+32)!=block||!be32(p+52))
        return IFS_FS_CORRUPT;
    unsigned type=be32(p+40)&MODE_TYPE,depth=be16(p+138);
    if((type!=MODE_DIR&&type!=MODE_FILE)||depth>2u||be64(p+160)||
       (type==MODE_DIR&&depth))return IFS_FS_UNSUPPORTED;
    if(be64(p+24)>=x->next){
        if(be64(p+24)==UINT64_MAX)return IFS_FS_UNSUPPORTED;
        x->next=be64(p+24)+1;
    }
    unsigned count=1;
    if(!depth&&be64(p+56)>B-DINODE_BYTES)return IFS_FS_UNSUPPORTED;
    for(unsigned j=0;depth&&j<DIRECT;++j){
        uint64_t b=be64(p+DINODE_BYTES+8u*j);
        if(!b)continue;
        if(b>=x->limit)return IFS_FS_CORRUPT;
        if((rc=ex_record(v,x,(unsigned)b,1)))return rc;
        ++count;
        if(depth==1)continue;
        if((rc=disk_block(v,(unsigned)b,ind)))return rc;
        if(!header(ind,5,500))return IFS_FS_CORRUPT;
        for(unsigned k=0;k<FAN;++k){
            uint64_t page=be64(ind+24u+8u*k);
            if(!page)continue;
            if(page>=x->limit)return IFS_FS_CORRUPT;
            if((rc=ex_record(v,x,(unsigned)page,1)))return rc;
            ++count;
        }
    }
    return be64(p+64)==count?0:IFS_FS_UNSUPPORTED;
}

static int ex_maps(const Volume *v,Exchange *x)
{
    Batch *q=&x->batch;
    for(unsigned i=0;i<v->groups;++i){
        const Group *g=v->rg+i;
        if(g->length>TX_MAX-q->count-8u)return IFS_FS_UNSUPPORTED;
        x->maps[i]=q->count;
        for(unsigned n=0;n<g->length;++n){
            unsigned index=q->count++;
            q->addr[index]=(unsigned)g->header+n;
            int rc=disk_block(v,q->addr[index],q->data[index]);if(rc)return rc;
            if(!header(q->data[index],n?3u:2u,n?300u:200u))return IFS_FS_CORRUPT;
        }
        uint8_t *p=q->data[x->maps[i]];
        if(be32(p+24)&0x0fu)return IFS_FS_UNSUPPORTED;
        unsigned check=be32(p+64);p32(p+64,0);
        if((check&&disk_hash(p,128)!=check)||be64(p+48)!=g->first||
           be32(p+56)!=g->count||be32(p+60)!=g->bitmap_bytes)return IFS_FS_CORRUPT;
        p32(p+64,check);
        x->total+=g->count;
    }
    for(unsigned i=0;i<v->groups;++i){
        const Group *g=v->rg+i;
        unsigned free=0,dinodes=0;
        for(unsigned bit=0;bit<g->count;++bit){
            uint8_t *p=ex_bitmap(v,x,i,bit);if(!p)return IFS_FS_CORRUPT;
            unsigned value=(*p>>((bit%4u)*2u))&3u;
            if(value==2)return IFS_FS_UNSUPPORTED;
            if(value==3){
                int rc=ex_owners(v,x,(unsigned)g->first+bit);if(rc)return rc;
                ++dinodes;
            }
            if(!value)++free;
        }
        const uint8_t *rg=x->batch.data[x->maps[i]];
        if(be32(rg+28)!=free||be32(rg+32)!=dinodes)return IFS_FS_CORRUPT;
        x->free+=free;x->dinodes+=dinodes;
    }
    for(unsigned i=0;i<v->groups;++i){
        const Group *g=v->rg+i;
        for(unsigned bit=0;bit<g->count;++bit){
            uint8_t *p=ex_bitmap(v,x,i,bit);
            if(!p||((*p>>((bit%4u)*2u))&3u)!=x->owners[g->first+bit])
                return IFS_FS_CORRUPT;
        }
    }
    return x->free==v->free_blocks?0:IFS_FS_CORRUPT;
}

static int ex_stage(Exchange *x,const Inode *i,unsigned *index)
{
    Batch *q=&x->batch;
    if(q->count>=TX_MAX)return IFS_FS_NO_SPACE;
    for(unsigned j=0;j<q->count;++j)
        if(i->ref.block==q->addr[j])return IFS_FS_CORRUPT;
    *index=q->count++;
    q->addr[*index]=(unsigned)i->ref.block;
    copy_bytes(q->data[*index],i->bytes,B);
    return 0;
}

static int ex_child(Volume *v,const Inode *dir,const char *name,unsigned n,Inode *target)
{
    Ref ref;int rc=lookup(v,dir,name,n,&ref);
    if(rc)return rc==IFS_FS_NOT_FOUND?IFS_FS_UNSUPPORTED:rc;
    return load_inode(v,ref,target);
}

static int ex_system_file(Volume *v,Exchange *x,const Inode *master,const char *name,
                          unsigned length,unsigned size,unsigned *index)
{
    Inode i;
    int rc=ex_child(v,master,name,length,&i);if(rc)return rc;
    if(i.height||i.size!=size||(i.mode&MODE_TYPE)!=MODE_FILE)
        return IFS_FS_UNSUPPORTED;
    return ex_stage(x,&i,index);
}

static int ex_scan(Volume *v,Exchange *x)
{
    Inode master,dir,node;
    int rc=ex_maps(v,x);if(rc)return rc;
    if((rc=load_inode(v,v->master,&master))||
       (rc=ex_child(v,&master,"jindex",6,&dir))||
       (rc=ex_child(v,&dir,"journal0",8,&node)))return rc;
    if(dir.entries!=3||node.size!=(uint64_t)JLEN*B)return IFS_FS_UNSUPPORTED;
    if((rc=clean_journal(v,&node)))return rc;
    if(v->seq>=UINT64_MAX-3||!v->seq)return IFS_FS_UNSUPPORTED;
    x->journal=(unsigned)node.ref.block;
    for(unsigned j=0;j<JLEN;++j){
        uint64_t address;
        rc=map_block(v,&node,j,&address);if(rc)return rc;
        if(!address||address>=x->limit||x->owners[address]!=1)return IFS_FS_CORRUPT;
        x->ring[j]=(unsigned)address;
    }
    if((rc=ex_child(v,&master,"per_node",8,&dir))||
       (rc=ex_child(v,&dir,"quota_change0",13,&node)))return rc;
    x->change=(unsigned)node.ref.block;
    if((rc=ex_child(v,&dir,"statfs_change0",14,&node)))return rc;
    if(node.height||node.size!=24u)return IFS_FS_UNSUPPORTED;
    x->local=(unsigned)node.ref.block;
    const uint8_t *local=node.bytes+DINODE_BYTES;
    if((rc=ex_system_file(v,x,&master,"statfs",6,24,&x->statfs))||
       (rc=ex_system_file(v,x,&master,"inum",4,8,&x->inum))||
       (rc=ex_system_file(v,x,&master,"quota",5,176,&x->quota)))return rc;
    const uint8_t *st=x->batch.data[x->statfs]+DINODE_BYTES;
    if(be64(st)+be64(local)!=x->total||be64(st+8)+be64(local+8)!=x->free||
       be64(st+16)+be64(local+16)!=x->dinodes)return IFS_FS_UNSUPPORTED;
    uint64_t next=be64(x->batch.data[x->inum]+DINODE_BYTES);
    if(next>x->next)x->next=next;
    if(!x->next||x->next>=UINT64_MAX-1)return IFS_FS_UNSUPPORTED;
    rc=load_inode(v,v->root,&node);if(rc)return rc;
    Ref ref;const uint8_t *n;unsigned length;
    rc=scan_dir(v,&node,NULL,0,UINT32_MAX,&ref,&n,&length);
    if(rc!=IFS_FS_END)return rc?rc:IFS_FS_CORRUPT;
    if((node.flags&~1u)||be32(node.bytes+52)!=2)return IFS_FS_UNSUPPORTED;
    for(unsigned off=DINODE_BYTES;off<B;off+=be16(node.bytes+off+20)){
        const uint8_t *e=node.bytes+off;
        if(!be64(e))continue;
        if(dot(e+DIR_HEADER,be16(e+22))||dotdot(e+DIR_HEADER,be16(e+22))){
            if(be64(e+8)!=v->root.block||be64(e)!=v->root.formal)return IFS_FS_CORRUPT;
            continue;
        }
        if(be16(e+24)!=8u)return IFS_FS_UNSUPPORTED;
        for(unsigned prev=DINODE_BYTES;prev<off;prev+=be16(node.bytes+prev+20))
            if(be64(node.bytes+prev+8)==be64(e+8))return IFS_FS_CORRUPT;
        ref=(Ref){be64(e),be64(e+8),8u};
        rc=load_inode(v,ref,&dir);if(rc)return rc;
        if(dir.flags||be32(dir.bytes+52)!=1u||dir.height>1u||
           be32(dir.bytes+44)||be32(dir.bytes+48)||(dir.mode&06000u)||
           dir.size>(uint64_t)DIRECT*B)return IFS_FS_UNSUPPORTED;
    }
    return ex_stage(x,&node,&x->root);
}

static int ex_load(Volume *v,Exchange **out)
{
    *out=NULL;
    if(v->dirty||v->plan)return IFS_FS_BUSY;
    const IfsFsHostRuntimeV2 *h=v->host;
    if((h->capabilities&IFS_FS_HOST_READ_ONLY)||!(h->capabilities&IFS_FS_HOST_EXCLUSIVE)||
       !(h->capabilities&IFS_FS_HOST_DURABLE)||!h->write_at||!h->flush)return IFS_FS_ACCESS;
    if(v->block!=B||h->volume_bytes>(UINT64_C(2)<<30)||!v->groups||
       !v->verified||h->volume_bytes%B||B%h->logical_sector_bytes)return IFS_FS_UNSUPPORTED;
    unsigned limit=(unsigned)(h->volume_bytes/B);
    Exchange *x=reserve(v,sizeof(*x)+limit);if(!x)return IFS_FS_NO_MEMORY;
    clear_bytes(x,sizeof(*x)+limit);x->limit=limit;
    int rc=ex_scan(v,x);
    if(rc)release(v,x);else *out=x;
    return rc;
}
static int ex_check(Volume *v)
{
    Exchange *x=NULL;
    int rc=ex_load(v,&x);
    release(v,x);
    return rc;
}

static int ex_toggle(Volume *v,Exchange *x,unsigned b,unsigned kind,unsigned claim_block)
{
    if(b>=x->limit||x->owners[b]!=(claim_block?0u:kind))return IFS_FS_CORRUPT;
    for(unsigned i=0;i<v->groups;++i){
        const Group *g=v->rg+i;
        if(b<g->first||b-g->first>=g->count)continue;
        unsigned bit=b-(unsigned)g->first,shift=(bit%4u)*2u;
        uint8_t *p=ex_bitmap(v,x,i,bit);
        if(!p||((*p>>shift)&3u)!=x->owners[b])return IFS_FS_CORRUPT;
        uint8_t *rg=x->batch.data[x->maps[i]];
        uint8_t *st=x->batch.data[x->statfs]+DINODE_BYTES;
        uint8_t *quota=x->batch.data[x->quota]+DINODE_BYTES;
        if((claim_block&&(!be32(rg+28)||!be64(st+8)))||
           (!claim_block&&kind==3&&(!be32(rg+32)||!be64(st+16))))return IFS_FS_UNSUPPORTED;
        *p^=(uint8_t)(kind<<shift);x->owners[b]=claim_block?(uint8_t)kind:0;
        int delta=claim_block?1:-1;
        p32(rg+28,be32(rg+28)-delta);
        p64(st+8,be64(st+8)-delta);
        x->free-=delta;
        if(kind==3){
            p32(rg+32,be32(rg+32)+delta);
            p64(st+16,be64(st+16)+delta);
            if(claim_block){
                if(be64(rg+40)>=UINT64_MAX-1)return IFS_FS_UNSUPPORTED;
                p64(rg+40,be64(rg+40)+1u);
                if(be64(rg+40)>x->next)x->next=be64(rg+40);
                p64(rg+40,x->next);
            }
        }
        for(unsigned at=16;at<=104;at+=88){
            uint64_t used=be64(quota+at);
            if((claim_block&&used==UINT64_MAX)||(!claim_block&&!used))
                return IFS_FS_UNSUPPORTED;
            p64(quota+at,used+delta);
        }
        return 0;
    }
    return IFS_FS_CORRUPT;
}

static int ex_allocate(Volume *v,Exchange *x,unsigned what,unsigned *out)
{
    for(unsigned i=0;i<v->groups;++i){
        const Group *g=v->rg+i;
        unsigned b=(unsigned)g->first,end=b+g->count;
        if(b<x->cursor)b=x->cursor;
        for(;b<end;++b)if(!x->owners[b]){
            int rc=ex_toggle(v,x,b,what,1);if(rc)return rc;
            *out=b;x->cursor=b+1;return 0;
        }
    }
    return IFS_FS_NO_SPACE;
}

static int ex_head(Volume *v,Exchange *x,unsigned pos,unsigned flags,unsigned tail)
{
    uint8_t p[B];
    log_header(p,pos,v->seq+1,flags,tail);
    p64(p+64,x->ring[pos]);p64(p+72,x->journal);
    p64(p+80,x->local);p64(p+88,x->change);
    p32(p+48,crc_update(UINT32_MAX,p+52,B-52,0x82f63b78u));
    int rc=page_io(v,x->ring[pos],p,0);if(!rc)rc=barrier(v);
    if(!rc){v->seq++;v->pos=pos;}
    return rc;
}

static int ex_commit(Volume *v,Exchange *x)
{
    Batch *q=&x->batch;
    for(unsigned i=0;i<v->groups;++i){
        uint8_t *rg=q->data[x->maps[i]];
        p32(rg+64,0);p32(rg+64,disk_hash(rg,128));
    }
    uint8_t page[B];
    unsigned n=0;
    for(unsigned j=0;j<q->count;++j){
        int rc=disk_block(v,q->addr[j],page);if(rc)return rc;
        if(equal(page,q->data[j],B))continue;
        if(n!=j){q->addr[n]=q->addr[j];copy_bytes(q->data[n],q->data[j],B);}
        ++n;
    }
    q->count=n;
    if(!n)return 0;
    int rc=barrier(v);if(rc)return rc;
    const unsigned tail=(v->pos+1u)%JLEN;
    descriptor(q,page);
    v->dirty=2;
    rc=page_io(v,x->ring[tail],page,0);
    for(unsigned j=0;!rc&&j<n;++j)
        rc=page_io(v,x->ring[(tail+j+1u)%JLEN],q->data[j],0);
    if(!rc)rc=barrier(v);
    if(!rc)rc=ex_head(v,x,(tail+n+1u)%JLEN,2,tail);
    for(unsigned j=0;!rc&&j<n;++j)rc=page_io(v,q->addr[j],q->data[j],0);
    if(!rc)rc=barrier(v);
    if(!rc){
        unsigned end=(v->pos+1u)%JLEN;
        rc=ex_head(v,x,end,1,end);
    }
    if(!rc){v->free_blocks=x->free;v->dirty=0;}
    return rc;
}

static int ex_name(const char *p,unsigned *length)
{
    if(!p||*p!='/')return 0;
    unsigned n=0;
    while(n<=NAME_LIMIT&&p[1+n])++n;
    *length=n;
    return legal(p+1,n);
}
static int ex_directory(uint8_t *p,Ref item,const char *name,unsigned len,unsigned stamp)
{
    uint8_t dir[B];
    copy_bytes(dir,p,DINODE_BYTES);clear_bytes(dir+DINODE_BYTES,B-DINODE_BYTES);
    unsigned next=DINODE_BYTES,last=0;
    p32(dir+148,0);
    for(unsigned off=DINODE_BYTES;off<B;off+=be16(p+off+20)){
        const uint8_t *e=p+off;
        if(!be64(e)||be64(e+8)==item.block)continue;
        unsigned n=be16(e+22);
        if(name&&n==len&&equal(e+DIR_HEADER,(const uint8_t *)name,n))return IFS_FS_EXISTS;
        unsigned used=(DIR_HEADER+n+7u)&~7u;
        if(used>B-next)return IFS_FS_CORRUPT;
        copy_bytes(dir+next,e,used);p16(dir+next+20,used);
        p32(dir+148,be32(dir+148)+1);
        last=next;next+=used;
    }
    if(name){
        if(((DIR_HEADER+len+7u)&~7u)>B-next)return IFS_FS_NO_SPACE;
        last=next;member(dir,next,(unsigned)item.block,item.formal,8,name,len);
    }
    if(!last)return IFS_FS_CORRUPT;
    p16(dir+last+20,B-last);
    if(stamp){p64(dir+80,stamp);p64(dir+88,stamp);}
    copy_bytes(p,dir,B);return 0;
}

static int ex_free_data(Volume *v,Exchange *x,const Inode *old)
{
    if(!old->height)return 0;
    for(unsigned n=0;n<DIRECT;++n){
        uint64_t b=be64(old->bytes+DINODE_BYTES+8u*n);
        if(!b)continue;
        if(b>=x->limit)return IFS_FS_CORRUPT;
        int rc=ex_toggle(v,x,(unsigned)b,1u,0);if(rc)return rc;
    }
    return 0;
}

static int ex_data(Volume *v,Exchange *x,const Inode *old,uint8_t *inode,
                   unsigned size,unsigned at,const void *data,unsigned n)
{
    unsigned pages=size>B-DINODE_BYTES?blocks(size):0;
    uint8_t page[B];
    clear_bytes(inode+DINODE_BYTES,B-DINODE_BYTES);
    for(unsigned j=0;j<(pages?pages:1u);++j){
        unsigned start=j*B,limit=size-start;
        if(limit>B)limit=B;
        clear_bytes(page,B);
        if(start<old->size){
            unsigned bytes=(unsigned)old->size-start;
            if(bytes>limit)bytes=limit;
            if(bytes){
                int rc=inode_read(v,old,start,page,bytes,1);if(rc)return rc;
            }
        }
        if(n&&start<at+n&&at<start+limit){
            unsigned low=at>start?at:start,high=at+n<start+limit?at+n:start+limit;
            copy_bytes(page+(low-start),(const uint8_t *)data+(low-at),high-low);
        }
        if(!pages){copy_bytes(inode+DINODE_BYTES,page,limit);break;}
        unsigned target;
        int rc=ex_allocate(v,x,1,&target);if(rc)return rc;
        rc=page_io(v,target,page,0);if(rc)return rc;
        p64(inode+DINODE_BYTES+8u*j,target);
        if(!j)p64(inode+112,target);
    }
    int rc=ex_free_data(v,x,old);if(rc)return rc;
    p64(inode+56,size);p64(inode+64,1u+pages);p16(inode+138,pages?1u:0u);
    return 0;
}

static int ex_change(Volume *v,unsigned op,const char *path,const char *to,
                     uint64_t at,const void *src,unsigned n)
{
    if(v->host->capabilities&IFS_FS_HOST_READ_ONLY)return IFS_FS_ACCESS;
    unsigned len=0,outlen=0;
    if(!ex_name(path,&len)||(op==IFS_FS_CORE_RENAME&&!ex_name(to,&outlen))||
       (!src&&n))return IFS_FS_INVALID;
    if(at>DIRECT*B||n>DIRECT*B-at)return IFS_FS_NO_SPACE;
    Exchange *x=NULL;
    int rc=ex_load(v,&x);if(rc)return rc;
    uint8_t *root=x->batch.data[x->root];
    const unsigned stamp=now(v);
    Inode dir,old;Ref ref;
    if((rc=load_inode(v,v->root,&dir)))goto done;
    rc=lookup(v,&dir,path+1,len,&ref);
    if(op==IFS_FS_CORE_CREATE){
        if(!rc){rc=IFS_FS_EXISTS;goto done;}
        if(rc!=IFS_FS_NOT_FOUND)goto done;
        unsigned b;
        if((rc=ex_allocate(v,x,3,&b)))goto done;
        ref=(Ref){x->next,b,8u};
        if((rc=ex_directory(root,ref,path+1,len,stamp)))goto done;
        unsigned i=x->batch.count++;
        x->batch.addr[i]=b;
        dinode(x->batch.data[i],b,ref.formal,MODE_FILE|0644,0,0,0,stamp);
        p64(x->batch.data[x->inum]+DINODE_BYTES,x->next+1);
    }else{
        if(rc)goto done;
        if((rc=load_inode(v,ref,&old)))goto done;
        if(op==IFS_FS_CORE_REMOVE){
            if((rc=ex_directory(root,ref,NULL,0,stamp))||
               (rc=ex_free_data(v,x,&old))||
               (rc=ex_toggle(v,x,(unsigned)ref.block,3,0)))goto done;
        }else{
            unsigned index;
            if((rc=ex_stage(x,&old,&index)))goto done;
            uint8_t *inode=x->batch.data[index];
            if(op==IFS_FS_CORE_RENAME){
                if((rc=ex_directory(root,ref,to+1,outlen,stamp)))goto done;
            }else{
                unsigned size=(unsigned)at+n;
                if(op==IFS_FS_CORE_WRITE){
                    if(!n)goto done;
                    if(old.size>size)size=(unsigned)old.size;
                }else if(op!=IFS_FS_CORE_TRUNCATE){rc=IFS_FS_UNSUPPORTED;goto done;}
                if((rc=ex_data(v,x,&old,inode,size,(unsigned)at,src,n)))goto done;
                if(stamp)p64(inode+80,stamp);
            }
            if(stamp)p64(inode+88,stamp);
        }
    }
    rc=ex_commit(v,x);
done:
    release(v,x);return rc;
}
