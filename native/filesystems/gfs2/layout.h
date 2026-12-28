/* SPDX-License-Identifier: GPL-3.0-or-later
 * GFS2 format 1802. Native structures described by gfs2_ondisk.h and
 * gfs2-utils c2770f5. All I/O, clocks and entropy come from Common V2.
 */
enum { B=4096, RG=17, MAX_RG=33, NAME_LIMIT=255, RUNS=64,
       FIRST=4096, FAN=509, DIRECT=483,
       MASTER=64, ROOT, JINDEX, PERNODE, RINDEX, INUM, STATFS, QUOTA,
       JOURNAL, CHANGE, LOCALSTAT, LOCALINUM, JIND, QC=JIND+5,
       RING=QC+256, JLEN=2048, USER=RING+JLEN, STRIDE=34,
       FILES=(FIRST-USER)/STRIDE, MAX_DATA=DIRECT*FAN };
_Static_assert(USER+FILES*STRIDE<=FIRST,"metadata address range");
typedef struct {unsigned at,n;} Run;
typedef struct {
    char name[NAME_LIMIT+1];
    unsigned len,size,count,stamp;
    uint64_t formal;
    Run run[RUNS];
    unsigned indirect[DIRECT];
} File;
typedef struct {
    unsigned first,end,length,created,free,dinodes;
    uint64_t next;
    uint8_t uuid[16],table[64];
    File file[FILES];
} State;
typedef struct {uint8_t bit[MAX_RG][B];} Bitmap;
static void copy_bytes(void*d,const void*s,unsigned n){uint8_t*p=d;const uint8_t*q=s;while(n--)*p++=*q++;}
static void clear_bytes(void*d,unsigned n){uint8_t*p=d;while(n--)*p++=0;}
static void p16(uint8_t *p,unsigned x){p[1]=(uint8_t)x;p[0]=(uint8_t)(x>>8);}
static void p32(uint8_t *p,unsigned x){p16(p+2,x);p16(p,x>>16);}
static void p64(uint8_t *p,uint64_t x){p32(p+4,(unsigned)x);p32(p,(unsigned)(x>>32));}
static int disk_block(const Volume *v,unsigned b,uint8_t *p)
{return ifs_fs_host_read_bytes_v2(v->host,(uint64_t)b*B,p,B);}
static void *reserve(const Volume *v,size_t n){return v->host->allocate(v->host->context,n);}
static void release(const Volume *v,void *p){if(p)v->host->release(v->host->context,p);}
static unsigned now(const Volume *v)
{return v->host->realtime_ns?(unsigned)(v->host->realtime_ns(v->host->context)/1000000000u):0;}
static int barrier(const Volume *v){return v->host->flush(v->host->context)?IFS_FS_IO_ERROR:0;}
static int raw_write(const Volume *v,unsigned b,const uint8_t *page)
{
    if(v->host->cancelled&&v->host->cancelled(v->host->context))return IFS_FS_BUSY;
    return ifs_fs_host_write_bytes_v2(v->host,(uint64_t)b*B,page,B);
}
static int page_io(const Volume *v,unsigned block,const uint8_t *page,int verify)
{
    int rc=verify?0:raw_write(v,block,page);if(rc)return rc;
    uint8_t actual[B];rc=disk_block(v,block,actual);if(rc)return rc;
    if(!equal(actual,page,B))return verify?IFS_FS_CORRUPT:IFS_FS_IO_ERROR;
    return 0;
}
static unsigned blocks(unsigned size){return (size+B-1)/B;}

static int geometry(const Volume *v,State *s)
{
    uint64_t bytes=v->host->volume_bytes;
    if(bytes<(64u<<20)||bytes>(UINT64_C(2)<<30)||bytes%B||
        B%v->host->logical_sector_bytes)return IFS_FS_UNSUPPORTED;
    clear_bytes(s,sizeof(*s));
    unsigned total=(unsigned)(bytes/B);
    for(unsigned n=1;n<=MAX_RG;n++){
        unsigned first=RG+n,count=(total-first)&~3u;
        if(count/4<=B-128+(n-1)*(B-24)){
            if(n>1&&count/4<=B-128+(n-2)*(B-24))return IFS_FS_UNSUPPORTED;
            s->length=n;s->first=first;s->end=first+count;return 0;
        }
    }
    return IFS_FS_UNSUPPORTED;
}
static unsigned ino(unsigned i){return USER+i*STRIDE;}
static unsigned indirs(unsigned n){return n>DIRECT?(n+FAN-1)/FAN:0;}
static unsigned number(unsigned b){return b-MASTER+1;}
static void meta(uint8_t *p,unsigned t)
{
    clear_bytes(p,B);p32(p,MAGIC);p32(p+4,t);p32(p+16,t*100);
}
static void identity(uint8_t *p,unsigned address,uint64_t formal)
{p64(p,formal);p64(p+8,address);}
static void build_sb(const State *s,uint8_t *p)
{
    meta(p,1);p32(p+24,FS_FORMAT);p32(p+28,MULTI_FORMAT);p32(p+36,B);p32(p+40,12);
    identity(p+48,MASTER,number(MASTER));identity(p+80,ROOT,number(ROOT));
    copy_bytes(p+96,"lock_nolock",12);copy_bytes(p+160,s->table,64);copy_bytes(p+256,s->uuid,16);
}
static void dinode(uint8_t *p,unsigned b,uint64_t formal,unsigned mode,unsigned flags,
                   unsigned size,unsigned n,unsigned stamp)
{
    meta(p,4);identity(p+24,b,formal);p32(p+40,mode);p32(p+52,1);p64(p+56,size);
    p64(p+64,1+n+indirs(n));p64(p+72,stamp);p64(p+80,stamp);p64(p+88,stamp);
    p64(p+104,b);p64(p+112,b);p64(p+120,formal);p32(p+128,flags);
    p16(p+138,indirs(n)?2:n?1:0);
}
static unsigned member(uint8_t *dir,unsigned off,unsigned b,uint64_t formal,
                       unsigned type,const char *name,unsigned n)
{
    uint8_t *p=dir+off;
    identity(p,b,formal);p32(p+16,disk_hash((const uint8_t *)name,n));
    unsigned len=(DIR_HEADER+n+7)&~7u;
    p16(p+20,len);p16(p+22,n);p16(p+24,type);copy_bytes(p+DIR_HEADER,name,n);
    p32(dir+148,be32(dir+148)+1);
    return len;
}
static void directory(const State *s,unsigned b,uint8_t *p)
{
    unsigned parent=b==MASTER||b==ROOT?b:MASTER;
    dinode(p,b,number(b),MODE_DIR|0755,b==ROOT?1:513,B-DINODE_BYTES,0,s->created);
    p32(p+52,b==MASTER?4:2);p32(p+132,1200);
    unsigned off=DINODE_BYTES,last;
    off+=member(p,off,b,number(b),4,".",1);
    last=off;off+=member(p,off,parent,number(parent),4,"..",2);
#define ITEM(b,t,name) do{last=off;off+=member(p,off,b,number(b),t,name,sizeof(name)-1);}while(0)
    if(b==MASTER){
        ITEM(JINDEX,4,"jindex");ITEM(PERNODE,4,"per_node");ITEM(RINDEX,8,"rindex");
        ITEM(INUM,8,"inum");ITEM(STATFS,8,"statfs");ITEM(QUOTA,8,"quota");
    }else if(b==JINDEX){
        ITEM(JOURNAL,8,"journal0");
    }else if(b==PERNODE){
        ITEM(CHANGE,8,"quota_change0");ITEM(LOCALSTAT,8,"statfs_change0");ITEM(LOCALINUM,8,"inum_range0");
    }else for(unsigned i=0;i<FILES;i++){
        const File *f=s->file+i;
        if(f->len){last=off;off+=member(p,off,ino(i),f->formal,8,f->name,f->len);}
    }
#undef ITEM
    p16(p+last+20,B-last);
}
static void system_page(const State *s,unsigned b,uint8_t *p)
{
    if(b<=PERNODE){directory(s,b,p);return;}
    uint8_t *d=p+DINODE_BYTES;
    unsigned count=s->end-s->first;
    unsigned room=B-DINODE_BYTES-2*((DIR_HEADER+2+7)&~7u);
    for(unsigned i=0;i<FILES;i++)if(s->file[i].len){
        unsigned bytes=(DIR_HEADER+s->file[i].len+7)&~7u;
        if(bytes>room||blocks(s->file[i].size)>MAX_DATA)return IFS_FS_NO_SPACE;
        room-=bytes;
    }
    if(b>=QC){meta(p,14);return;}
    if(b>=JIND){
        meta(p,5);
        unsigned from=(b-JIND)*FAN;
        for(unsigned k=0;k<FAN&&k+from<JLEN;k++)p64(p+24+k*8,RING+from+k);
        return;
    }
    unsigned n=b==JOURNAL?JLEN:b==CHANGE?256:0;
    dinode(p,b,number(b),MODE_FILE|0600,n?512:513,n*B,n,s->created);
    if(b==JOURNAL){for(unsigned j=0;j<5;j++)p64(d+j*8,JIND+j);}
    if(b==CHANGE){for(unsigned j=0;j<n;j++)p64(d+j*8,QC+j);}
    if(b==LOCALSTAT)p64(p+56,24);
    if(b==LOCALINUM)p64(p+56,16);
    if(b==INUM){p64(p+56,8);p64(d,s->next);}
    if(b==STATFS){
        p64(p+56,24);p64(d,count);p64(d+8,s->free);p64(d+16,s->dinodes);
    }
    if(b==QUOTA){
        p64(p+56,176);p32(p+132,1500);
        uint64_t used=1;
        for(unsigned i=0;i<FILES;i++)if(s->file[i].len){
            unsigned data=blocks(s->file[i].size);used+=1+data+indirs(data);
        }
        p64(d+16,used);p64(d+104,used);
    }
    if(b==RINDEX){
        p64(p+56,96);p32(p+132,1100);p64(d,RG);p32(d+8,s->length);
        p64(d+16,s->first);p32(d+24,count);p32(d+28,count/4);
    }
}
static uint8_t *bitptr(Bitmap *m,unsigned index)
{
    unsigned at=index/4;
    if(at<B-128)return m->bit[0]+128+at;
    at-=B-128;
    if(at/(B-24)>=MAX_RG-1)return NULL;
    return m->bit[1+at/(B-24)]+24+at%(B-24);
}
static int claim(State *s,Bitmap *m,unsigned b,unsigned what)
{
    if(b<s->first||b>=s->end)return IFS_FS_CORRUPT;
    unsigned bit=b-s->first,shift=(bit%4)*2;
    uint8_t *p=bitptr(m,bit);
    if(!p||((*p>>shift)&3))return IFS_FS_CORRUPT;
    *p|=(uint8_t)(what<<shift);s->free--;s->dinodes+=what==3;return 0;
}
static int describe(State *s,Bitmap *m)
{
    unsigned count=s->end-s->first;
    s->free=count;s->dinodes=0;
    for(unsigned i=0;i<s->length;i++)meta(m->bit[i],i?3:2);
    for(unsigned b=MASTER;b<USER;b++){
        int rc=claim(s,m,b,b<JIND?3:1);if(rc)return rc;
    }
    for(unsigned i=0;i<FILES;i++){
        const File *f=s->file+i;if(!f->len)continue;
        int rc=claim(s,m,ino(i),3);if(rc)return rc;
        unsigned n=blocks(f->size),seen=0;
        for(unsigned j=0;j<indirs(n);j++){
            unsigned addr=f->indirect[j];
            if(addr<USER||addr>=FIRST||(addr-USER)%STRIDE==0)return IFS_FS_CORRUPT;
            rc=claim(s,m,addr,1);if(rc)return rc;
        }
        for(unsigned j=0;j<f->count;j++){
            Run r=f->run[j];
            if(r.at<FIRST||r.n>n-seen||!r.n||r.at>=s->end||r.n>s->end-r.at)return IFS_FS_CORRUPT;
            for(unsigned k=0;k<r.n;k++){rc=claim(s,m,r.at+k,1);if(rc)return rc;}
            seen+=r.n;
        }
        if(seen!=n)return IFS_FS_CORRUPT;
    }
    uint8_t *p=m->bit[0];
    p32(p+28,s->free);p32(p+32,s->dinodes);p64(p+40,s->next);
    p64(p+48,s->first);p32(p+56,count);p32(p+60,count/4);
    p32(p+64,disk_hash(p,128));return 0;
}
static void log_header(uint8_t *p,unsigned pos,uint64_t seq,unsigned flags,unsigned tail)
{
    meta(p,8);p64(p+24,seq);p32(p+32,0x80000000u|flags);
    p32(p+36,tail);p32(p+40,pos);p32(p+44,disk_hash(p,48));
    p64(p+64,RING+pos);p64(p+72,JOURNAL);p64(p+80,LOCALSTAT);p64(p+88,CHANGE);
    p32(p+48,crc_update(UINT32_MAX,p+52,B-52,0x82f63b78u));
}
static int format_impl(const IfsFsHostRuntimeV2 *h,uint32_t variant,const char *label,uint32_t flags)
{
    if(!ifs_fs_host_v2_valid(h))return IFS_FS_INVALID;
    if((h->capabilities&(IFS_FS_HOST_READ_ONLY|IFS_FS_HOST_EXCLUSIVE|IFS_FS_HOST_DURABLE))!=
        (IFS_FS_HOST_EXCLUSIVE|IFS_FS_HOST_DURABLE))return IFS_FS_ACCESS;
    if(variant!=FS_FORMAT||flags)return IFS_FS_UNSUPPORTED;
    Volume v={.host=h,.block=B};
    State *s=reserve(&v,sizeof(*s));if(!s)return IFS_FS_NO_MEMORY;
    Bitmap *m=reserve(&v,sizeof(*m));if(!m){release(&v,s);return IFS_FS_NO_MEMORY;}
    int rc=geometry(&v,s);
    if(!rc&&label)for(unsigned j=0;label[j];j++){
        if(j>=63||label[j]<32||label[j]>126){rc=IFS_FS_INVALID;break;}
        s->table[j]=(uint8_t)label[j];
    }
    if(!rc)rc=ifs_fs_host_random_bytes_v2(h,s->uuid,16);
    if(!rc){
        s->uuid[6]=(s->uuid[6]&15)|64;s->uuid[8]=(s->uuid[8]&63)|128;
        s->next=number(LOCALINUM)+1;s->created=now(&v);
        rc=describe(s,m);
    }
    uint8_t page[B];clear_bytes(page,B);
    if(!rc)rc=page_io(&v,16,page,0);
    if(!rc)rc=barrier(&v);
    for(unsigned j=0;!rc&&j<s->length;j++)rc=page_io(&v,RG+j,m->bit[j],0);
    for(unsigned b=MASTER;!rc&&b<RING;b++){system_page(s,b,page);rc=page_io(&v,b,page,0);}
    for(unsigned k=0;!rc&&k<JLEN;k++){
        log_header(page,k,k+1,1,0);rc=page_io(&v,RING+k,page,0);
    }
    if(!rc)rc=barrier(&v);
    if(!rc){build_sb(s,page);rc=page_io(&v,16,page,0);}
    if(!rc)rc=barrier(&v);
    if(!rc){uint32_t found=0;rc=probe(h,&found);}
    release(&v,m);release(&v,s);return rc;
}
static int profile(IfsFsFormatProfileV2 *p)
{
    if(!p||p->structure_bytes<sizeof(*p))return IFS_FS_INVALID;
    *p=(IfsFsFormatProfileV2){.structure_bytes=sizeof(*p),
        .flags=IFS_FS_FORMAT_ACCEPTS_LABEL|IFS_FS_FORMAT_REQUIRE_CHECK,
        .format_variant=FS_FORMAT,.probe_variant=FS_FORMAT,.exact_block_bytes=B,
        .layout=IFS_FS_LAYOUT_MULTI_EXTENT,.minimum_bytes=64u<<20,
        .recommended_bytes=256u<<20,.maximum_bytes=UINT64_C(2)<<30};
    return 0;
}
static const IfsFsFormatProfileOpsV2 format_ops={
    .header={2,sizeof(format_ops),IFS_FS_GROUP_FORMAT_PROFILE,0,IFS_FS_FORMAT_PROFILE_DEFAULT},
    .get_default=profile};
