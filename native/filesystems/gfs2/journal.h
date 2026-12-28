/* SPDX-License-Identifier: GPL-3.0-or-later
 * One native GFS2 metadata log descriptor per update. File data are
 * copy-on-write. The descriptor and its complete log images must be
 * durable before the new log head is published. A clean head follows
 * only after every metadata block is home. No auxiliary disk records.
 */
enum { TX_MAX=(B-72)/8 };
typedef struct {
    unsigned count,addr[TX_MAX],seen[TX_MAX];
    uint8_t data[TX_MAX][B];
} Batch;

static int legal(const char *name,unsigned n)
{
    if(!n||n>NAME_LIMIT||(n==1&&name[0]=='.')||
       (n==2&&name[0]=='.'&&name[1]=='.'))return 0;
    for(unsigned i=0;i<n;i++)if(name[i]<32||name[i]>126||name[i]=='/')return 0;
    return 1;
}
static int add_run(File *f,unsigned b,unsigned n)
{
    if(!n)return 0;
    if(f->count){
        Run *last=f->run+f->count-1;
        if(last->at+last->n==b){last->n+=n;return 0;}
    }
    if(f->count>=RUNS)return IFS_FS_NO_SPACE;
    f->run[f->count++]=(Run){b,n};return 0;
}

static unsigned ptr_at(const File *f,unsigned k)
{
    for(unsigned j=0;j<f->count;j++){
        if(k<f->run[j].n)return f->run[j].at+k;
        k-=f->run[j].n;
    }
    return 0;
}
static int read_view(const Volume *v,unsigned b,uint8_t *page)
{
    Batch *log=v->pending;
    if(log)for(unsigned j=0;j<log->count;j++)if(log->addr[j]==b){
        copy_bytes(page,log->data[j],B);return 0;
    }
    return disk_block(v,b,page);
}
static int record_page(const Volume *v,Batch *next,unsigned b,const uint8_t *data)
{
    uint8_t old[B];int rc=read_view(v,b,old);if(rc)return rc;
    if(!next){
        if(!equal(old,data,B))return IFS_FS_CORRUPT;
        Batch *log=v->pending;
        if(log)for(unsigned j=0;j<log->count;j++)if(log->addr[j]==b)log->seen[j]=1;
        return 0;
    }
    if(equal(old,data,B))return 0;
    if(next->count>=TX_MAX)return IFS_FS_NO_SPACE;
    unsigned i=next->count++;
    next->addr[i]=b;copy_bytes(next->data[i],data,B);return 0;
}
static int render(Volume *v,State *s,Batch *out)
{
    Bitmap *m=reserve(v,sizeof(*m));if(!m)return IFS_FS_NO_MEMORY;
    int rc=describe(s,m);
    for(unsigned j=0;!rc&&j<s->length;j++)rc=record_page(v,out,RG+j,m->bit[j]);
    release(v,m);
    uint8_t p[B];
    for(unsigned b=MASTER;!rc&&b<RING;b++){
        if(out&&b!=ROOT&&b!=INUM&&b!=STATFS&&b!=QUOTA)continue;
        system_page(s,b,p);rc=record_page(v,out,b,p);
    }
    for(unsigned i=0;!rc&&i<FILES;i++){
        const File *f=s->file+i;
        if(!f->len)continue;
        if(out&&equal((const uint8_t *)f,(const uint8_t *)(((State *)v->state)->file+i),sizeof(File)))continue;
        unsigned addr=ino(i),n=blocks(f->size),ind=indirs(n);
        dinode(p,addr,f->formal,MODE_FILE|0644,0,f->size,n,f->stamp);
        for(unsigned k=0;k<(ind?ind:n);k++)
            p64(p+DINODE_BYTES+8*k,ind?f->indirect[k]:ptr_at(f,k));
        rc=record_page(v,out,addr,p);
        for(unsigned j=0;!rc&&j<ind;j++){
            meta(p,5);
            for(unsigned k=0;k<FAN&&j*FAN+k<n;k++)p64(p+24+8*k,ptr_at(f,j*FAN+k));
            rc=record_page(v,out,f->indirect[j],p);
        }
    }
    return rc;
}
static int decode(Volume *v,State *s)
{
    int rc=geometry(v,s);if(rc)return rc;
    uint8_t p[B],root[B],ptr[B];rc=disk_block(v,16,p);if(rc)return rc;
    copy_bytes(s->uuid,p+256,16);copy_bytes(s->table,p+160,64);
    if(!s->uuid[6]||s->table[63])return IFS_FS_UNSUPPORTED;
    build_sb(s,p);rc=page_io(v,16,p,1);if(rc)return rc;
    rc=read_view(v,MASTER,p);if(rc)return rc;
    s->created=be32(p+76);
    rc=read_view(v,INUM,p);if(rc)return rc;
    s->next=be64(p+DINODE_BYTES);
    if(s->next<=number(LOCALINUM))return IFS_FS_CORRUPT;
    rc=read_view(v,ROOT,root);if(rc)return rc;
    unsigned last=0;
    for(unsigned off=DINODE_BYTES;off<B;){
        if(B-off<DIR_HEADER)return IFS_FS_CORRUPT;
        const uint8_t *d=root+off;
        unsigned rec=be16(d+20),len=be16(d+22);
        if(rec<DIR_HEADER||rec%8||rec>B-off||!len||len>rec-DIR_HEADER)return IFS_FS_CORRUPT;
        off+=rec;
        if(dot(d+DIR_HEADER,len)||dotdot(d+DIR_HEADER,len))continue;
        uint64_t b=be64(d+8),id=be64(d);
        if(!legal((const char *)d+DIR_HEADER,len)||b<USER||b>=ino(FILES)||
           (b-USER)%STRIDE||id<=number(LOCALINUM)||id>=s->next)return IFS_FS_UNSUPPORTED;
        unsigned i=(unsigned)(b-USER)/STRIDE;
        if(i<last)return IFS_FS_CORRUPT;
        for(unsigned j=0;j<i;j++){
            const File *f=s->file+j;
            if(f->formal==id||(f->len==len&&equal((const uint8_t *)f->name,d+DIR_HEADER,len)))
                return IFS_FS_CORRUPT;
        }
        last=i+1;
        File *f=s->file+i;f->formal=id;f->len=len;copy_bytes(f->name,d+DIR_HEADER,len);
        rc=read_view(v,ino(i),p);if(rc)return rc;
        if(be64(p+56)>(uint64_t)MAX_DATA*B)return IFS_FS_UNSUPPORTED;
        f->size=be32(p+60);f->stamp=be32(p+76);
        unsigned n=blocks(f->size),ind=indirs(n);
        for(unsigned j=0;j<n;j++){
            if(ind&&j%FAN==0){
                uint64_t meta_block=be64(p+DINODE_BYTES+8*(j/FAN));
                if(meta_block<USER||meta_block>=FIRST||(meta_block-USER)%STRIDE==0)
                    return IFS_FS_CORRUPT;
                f->indirect[j/FAN]=(unsigned)meta_block;
                rc=read_view(v,(unsigned)meta_block,ptr);if(rc)return rc;
            }
            uint64_t a=be64(ind?ptr+24+(j%FAN)*8:p+DINODE_BYTES+j*8);
            if(a<FIRST||a>=s->end)return IFS_FS_CORRUPT;
            rc=add_run(f,(unsigned)a,1);if(rc)return rc;
        }
    }
    rc=render(v,s,NULL);if(rc)return rc;
    Batch *log=v->pending;
    if(log)for(unsigned j=0;j<log->count;j++)if(!log->seen[j])return IFS_FS_CORRUPT;
    return 0;
}
static void descriptor(const Batch *q,uint8_t *p)
{
    meta(p,9);p32(p+24,300);p32(p+28,q->count+1);p32(p+32,q->count);
    for(unsigned j=0;j<q->count;j++)p64(p+72+8*j,q->addr[j]);
}
static int read_log(Volume *v)
{
    uint8_t p[B],expected[B];
    unsigned tail=0,flags=0;
    v->seq=0;
    for(unsigned j=0;j<JLEN;j++){
        int rc=disk_block(v,RING+j,p);if(rc)return rc;
        if(!header(p,8,800))continue;
        unsigned f=be32(p+32)&0x7fffffffu,t=be32(p+36);
        uint64_t seq=be64(p+24);
        if((f!=1&&f!=2)||t>=JLEN||!seq)return IFS_FS_UNSUPPORTED;
        log_header(expected,j,seq,f,t);
        if(!equal(p,expected,B))return IFS_FS_CORRUPT;
        if(seq==v->seq)return IFS_FS_CORRUPT;
        if(seq>v->seq){v->seq=seq;v->pos=j;tail=t;flags=f;}
    }
    if(!v->seq||v->seq>=UINT64_MAX-2)return IFS_FS_CORRUPT;
    if(flags==1)return 0;
    int rc=disk_block(v,RING+tail,p);if(rc)return rc;
    unsigned count=be32(p+32);
    if(!count||count>TX_MAX||(tail+count+1)%JLEN!=v->pos)return IFS_FS_CORRUPT;
    Batch *q=reserve(v,sizeof(*q));if(!q)return IFS_FS_NO_MEMORY;
    v->pending=q;v->dirty=1;q->count=count;
    for(unsigned j=0;j<count;j++){
        uint64_t b=be64(p+72+8*j);
        if(!((b>=RG&&b<RG+MAX_RG)||b==ROOT||b==INUM||b==STATFS||b==QUOTA||
             (b>=USER&&b<FIRST)))return IFS_FS_CORRUPT;
        for(unsigned k=0;k<j;k++)if(b==q->addr[k])return IFS_FS_CORRUPT;
        q->addr[j]=(unsigned)b;q->seen[j]=0;
        rc=disk_block(v,RING+(tail+j+1)%JLEN,q->data[j]);if(rc)return rc;
    }
    descriptor(q,expected);
    return equal(expected,p,B)?0:IFS_FS_CORRUPT;
}
static int write_head(Volume *v,unsigned pos,unsigned flags,unsigned tail)
{
    uint8_t p[B];log_header(p,pos,v->seq+1,flags,tail);
    int rc=page_io(v,RING+pos,p,0);if(!rc)rc=barrier(v);
    if(!rc){v->seq++;v->pos=pos;}
    return rc;
}
static int checkpoint(Volume *v,const Batch *q)
{
    for(unsigned j=0;j<q->count;j++){
        int rc=page_io(v,q->addr[j],q->data[j],0);if(rc)return rc;
    }
    int rc=barrier(v);if(rc)return rc;
    unsigned end=(v->pos+1)%JLEN;
    return write_head(v,end,1,end);
}
static int commit_state(Volume *v,State *s)
{
    if(v->seq>=UINT64_MAX-3)return IFS_FS_NO_SPACE;
    Batch *q=reserve(v,sizeof(*q));if(!q)return IFS_FS_NO_MEMORY;
    q->count=0;
    int rc=render(v,s,q);
    if(!rc&&q->count){
        unsigned tail=(v->pos+1)%JLEN;
        uint8_t page[B];descriptor(q,page);
        v->dirty=2;
        rc=page_io(v,RING+tail,page,0);
        for(unsigned j=0;!rc&&j<q->count;j++)rc=page_io(v,RING+(tail+j+1)%JLEN,q->data[j],0);
        if(!rc)rc=barrier(v);
        if(!rc)rc=write_head(v,(tail+q->count+1)%JLEN,2,tail);
        if(!rc)rc=checkpoint(v,q);
        if(!rc){v->free_blocks=s->free;v->dirty=0;}
    }
    release(v,q);return rc;
}
