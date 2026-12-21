/* A YouTube search without a computer: POST /search, 60 KB of JSON, of which each result's id, title and length are kept
 * as the lines `LENGTH title TAB https://www.youtube.com/watch?v=ID` that the list on screen uses (picoos counts the newlines). Live streams (no
 * length) are left out: the player cannot play them yet. Needs ythttp.h and ytjson.h first. Reading stops when the page is full. */
#define YTS_ROWS 8
static const char yts_path[]="/youtubei/v1/search?prettyPrint=false";
static struct {
    unsigned char pend,cap,arm,want,page,lines,done; /* pend: 1 id, 2 text comes next; cap: 1 id, 2 title, 3 length; want: 2 title, 3 length */
    unsigned rdepth,seen,idl,tl,ll,outn,outcap; char id[12],title[44],length[12]; char *out;
} ys;
/* `query` words; page 0..: the rows 8*page+1 .. 8*page+8 */
static void yts_start(char *out,unsigned cap,int page){
    yth_reset(); ytj_reset(); memset(&ys,0,sizeof ys);
    ys.out=out; ys.outcap=cap; ys.page=(unsigned char)page; if(cap)out[0]=0;
}
static int yts_request(char *buf,unsigned n,const char *query){
    char f[200]; unsigned k=(unsigned)snprintf(f,sizeof f,"\"query\":\"");
    for(;*query&&k+8<sizeof f-40;query++){
        unsigned char c=(unsigned char)*query;
        if(c=='"'||c=='\\'){f[k++]='\\'; f[k++]=(char)c;}
        else if(c>=32&&c<127)f[k++]=(char)c;
    }
    k+=(unsigned)snprintf(f+k,sizeof f-k,"\",\"params\":\"EgIQAQ%%3D%%3D\","); /* only videos */
    return yth_post(buf,n,yts_path,f,0);
}
static void yts_emit(void){ /* the result that just ended */
    int ok=ys.idl==11&&ys.ll>0;
    if(ok){
        unsigned i=ys.seen++;
        if(i>=(unsigned)ys.page*YTS_ROWS&&ys.lines<YTS_ROWS){
            while(ys.tl&&ys.title[ys.tl-1]==' ')ys.tl--;
            int w=snprintf(ys.out+ys.outn,ys.outcap-ys.outn,"%8s %.*s\thttps://www.youtube.com/watch?v=%s\n",ys.length,(int)ys.tl,ys.title,ys.id);
            if(w>0&&ys.outn+(unsigned)w+2<ys.outcap){ys.outn+=(unsigned)w; ys.lines++;}
            if(ys.lines==YTS_ROWS)ys.done=1;
        }
    }
}
static void yts_key(const char *k,unsigned len){
    ys.pend=0;
    if(len==20&&!memcmp(k,"compactVideoRenderer",16)&&yj.depth>0){ys.arm=1; return;}
    if(!ys.rdepth)return;
    if(yj.depth==ys.rdepth){
        if(len==7&&!memcmp(k,"videoId",7))ys.pend=1;
        else if(len==5&&!memcmp(k,"title",5)){ys.want=2; ys.tl=0;}
        else if(len==10&&!memcmp(k,"lengthText",10)){ys.want=3; ys.ll=0;}
    }else if(len==4&&!memcmp(k,"text",4)&&ys.want)ys.pend=2;
}
static void yts_sbegin(void){ ys.cap=ys.pend==1?1:ys.pend==2?ys.want:0; if(ys.cap==1)ys.idl=0; ys.pend=0; }
static void yts_send(void){ ys.cap=0; }
static void yts_chr(unsigned c){
    switch(ys.cap){
    case 1: if(ys.idl<11&&(((c|32)>='a'&&(c|32)<='z')||(c>='0'&&c<='9')||c=='_'||c=='-'))ys.id[ys.idl++]=(char)c; ys.id[ys.idl]=0; break;
    case 2: if(c>=32&&c<127&&ys.tl<40&&!(c==' '&&(!ys.tl||ys.title[ys.tl-1]==' ')))ys.title[ys.tl++]=(char)c; break; /* the screen has no emoji */
    case 3: if(ys.ll<10&&((c>='0'&&c<='9')||c==':'))ys.length[ys.ll++]=(char)c; ys.length[ys.ll]=0; break;
    }
}
static void yts_num(unsigned char d,int first){ (void)d; (void)first; ys.pend=0; }
static void yts_numend(void){}
static int yts_punct(unsigned char c){
    ys.pend=0;
    if(c=='{'){ if(ys.arm){ys.arm=0; ys.rdepth=yj.depth+1; ys.idl=ys.tl=ys.ll=0; ys.want=0; ys.length[0]=0;} }
    else if(c=='}'&&ys.rdepth){
        if(yj.depth+1==ys.rdepth){ys.rdepth=0; yts_emit(); return ys.done;}
        if(yj.depth==ys.rdepth)ys.want=0; /* the title or length object is over */
    }
    return 0;
}
static const struct ytj_hooks yts_hooks={yts_key,yts_sbegin,yts_chr,yts_send,yts_num,yts_numend,yts_punct};
static int yts_byte(unsigned char c){ return ytj_byte(c,&yts_hooks); }
/* 1 = the page is full, 0 = more bytes please, -1 = refused or broken. After the answer ends, ys.lines says how many rows there are. */
static int yts_feed(const unsigned char *p,unsigned n){ return yth_feed(p,n,yts_byte); }
/* the answer ended or the page filled: how many rows there are (each ends in a newline, nothing after the last) */
static int yts_finish(void){ return ys.lines; }
