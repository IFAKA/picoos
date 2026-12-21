/* The video's address without a computer: one POST to YouTube's /player (the request of the Android VR app, as the
 * Morphe patches send it) answers 60 KB of JSON with the address of every format. That does not fit in memory, so the
 * answer is read as it arrives: HTTP head, chunks, then a JSON scan that keeps only the url of one itag.
 * Plain C with no SDK, so the Mac tests it. Feed bytes with ytp_feed; the url is in ytp_url once it returns 1. */
#include <stdio.h>
#include <string.h>
#define YTP_URL 3500
#define YTP_ITAG 160 /* 144p H.264, what the player decodes */
#ifndef YTP_BUF
static char ytp_url_store[YTP_URL];
#define YTP_BUF ytp_url_store /* the includer may give its own, to not keep two */
#endif
#define ytp_url YTP_BUF
static const char ytp_host[]="www.youtube.com", ytp_path[]="/youtubei/v1/player?prettyPrint=false";
enum {YH_STATUS,YH_LINES,YH_BODY};                                  /* the head: first line, other lines, then the body */
enum {YC_SIZE,YC_EXT,YC_SIZE_LF,YC_DATA,YC_DATA_CR,YC_DATA_LF,YC_END}; /* chunk framing */
enum {YK_NONE,YK_KEY,YK_URL};                                        /* what the string being read is */
enum {YE_NONE,YE_ITAG,YE_URL};                                       /* which value comes after the key just read */
static struct {
    unsigned char head,chunked,cs,seen_cr,in_str,esc,u_left,kind,pend,in_num,have_itag,over,prev;
    char line[40],key[8];
    unsigned line_len,left,depth,odepth,itag,klen,uni,len;
} yp;
static int ytp_request(char *buf,unsigned n,const char *id){ /* the POST, or 0 if it does not fit; id: 11 characters */
    char body[320];
    int b=snprintf(body,sizeof body,"{\"videoId\":\"%.11s\",\"contentCheckOk\":true,\"racyCheckOk\":true,\"context\":{\"client\":"
        "{\"clientName\":\"ANDROID_VR\",\"clientVersion\":\"1.64.34\",\"hl\":\"en\",\"deviceMake\":\"Pico\",\"deviceModel\":\"A8110\","
        "\"osName\":\"Android\",\"osVersion\":\"10\",\"androidSdkVersion\":29}}}",id);
    int r=snprintf(buf,n,"POST %s HTTP/1.1\r\nHost: %s\r\n"
        "User-Agent: com.google.android.apps.youtube.vr.pico/1.64.34 (Linux; U; Android 10; A8110 Build/5.13.7) gzip\r\n"
        "Content-Type: application/json\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",ytp_path,ytp_host,b,body);
    return r>0&&(unsigned)r<n?r:0;
}
static void ytp_reset(void){ memset(&yp,0,sizeof yp); ytp_url[0]=0; }
static void ytp_put(char c){ if(yp.len+1<YTP_URL)ytp_url[yp.len++]=c; else yp.over=1; }
static void ytp_fresh(void){ yp.have_itag=0; yp.itag=0; yp.len=0; yp.over=0; yp.in_num=0; } /* a new array element starts */
/* One byte of JSON. 1 = the object that holds the wanted itag has its url (checked when the object closes). */
static int ytp_json(unsigned char c){
    if(yp.in_str){
        if(yp.u_left){ /* \uXXXX: in a url that is & or = or the like, one byte */
            yp.uni=yp.uni<<4|(c<='9'?c-'0':(c|32)-'a'+10);
            if(!--yp.u_left&&yp.kind==YK_URL)ytp_put((char)yp.uni);
            return 0;
        }
        if(yp.esc){ yp.esc=0; if(c=='u'){yp.u_left=4; yp.uni=0; return 0;} } /* \" \\ \/ stand for themselves */
        else if(c=='\\'){yp.esc=1; return 0;}
        else if(c=='"'){
            yp.in_str=0;
            if(yp.kind==YK_KEY)yp.pend=yp.depth!=yp.odepth?YE_NONE:yp.klen==4&&!memcmp(yp.key,"itag",4)?YE_ITAG:
                                       yp.klen==3&&!memcmp(yp.key,"url",3)?YE_URL:YE_NONE;
            yp.kind=YK_NONE; yp.prev='"'; return 0;
        }
        if(yp.kind==YK_KEY){ if(yp.klen<sizeof yp.key)yp.key[yp.klen]=c; yp.klen++; }
        else if(yp.kind==YK_URL)ytp_put(c);
        return 0;
    }
    if(yp.in_num&&(c<'0'||c>'9')){yp.in_num=0; yp.have_itag=1;}
    if(c==' '||c=='\n'||c=='\r'||c=='\t'||c==':')return 0;
    if(c=='"'){
        yp.in_str=1;
        if(yp.pend==YE_URL){yp.kind=YK_URL; yp.len=0; yp.over=0;} else {yp.kind=YK_KEY; yp.klen=0;}
        yp.pend=YE_NONE;
    }else if(c>='0'&&c<='9'&&yp.pend==YE_ITAG){
        if(!yp.in_num){yp.in_num=1; yp.itag=0;}
        yp.itag=yp.itag*10+(c-'0');
    }else{
        yp.pend=YE_NONE;
        if(c=='{'){ if(yp.prev=='['||yp.prev==','){ytp_fresh(); yp.odepth=yp.depth+1;} yp.depth++; }
        else if(c=='['){yp.depth++;}
        else if(c=='}'||c==']'){
            if(yp.depth)yp.depth--;
            if(c=='}'&&yp.depth+1==yp.odepth&&yp.have_itag&&yp.itag==YTP_ITAG&&yp.len&&!yp.over){ytp_url[yp.len]=0; return 1;}
        }
    }
    yp.prev=c;
    return 0;
}
static int ytp_line(void){ /* a finished head line: 0 = fine, -1 = not a 200 */
    unsigned n=yp.line_len<sizeof yp.line?yp.line_len:sizeof yp.line;
    if(yp.head==YH_STATUS)return n>=12&&!memcmp(yp.line+9,"200",3)?0:-1;
    static const char te[]="transfer-encoding:";
    unsigned i=0; while(i<sizeof te-1&&i<n&&(yp.line[i]|32)==te[i])i++;
    if(i==sizeof te-1)for(unsigned j=i;j+7<=n;j++)if(!memcmp(yp.line+j,"chunked",7))yp.chunked=1;
    return 0;
}
/* 1 = the url is ready, 0 = more bytes please, -1 = refused or broken */
static int ytp_feed(const unsigned char *p,unsigned n){
    for(;n;p++,n--){
        unsigned char c=*p;
        if(yp.head!=YH_BODY){
            if(c=='\n'){
                if(yp.head==YH_LINES&&yp.line_len==0){yp.head=YH_BODY; yp.cs=yp.chunked?YC_SIZE:YC_DATA; yp.left=0; continue;}
                if(ytp_line())return -1;
                yp.head=YH_LINES; yp.line_len=0;
            }else if(c!='\r'){ if(yp.line_len<sizeof yp.line)yp.line[yp.line_len]=c; yp.line_len++; }
            continue;
        }
        switch(yp.cs){
        case YC_SIZE:
            if(c>='0'&&c<='9')yp.left=yp.left<<4|(c-'0');
            else if((c|32)>='a'&&(c|32)<='f')yp.left=yp.left<<4|((c|32)-'a'+10);
            else if(c=='\r')yp.cs=YC_SIZE_LF;
            else yp.cs=YC_EXT;
            continue;
        case YC_EXT: if(c=='\r')yp.cs=YC_SIZE_LF; continue;
        case YC_SIZE_LF: if(c=='\n')yp.cs=yp.left?YC_DATA:YC_END; continue;
        case YC_DATA_CR: if(c=='\r')yp.cs=YC_DATA_LF; continue;
        case YC_DATA_LF: if(c=='\n'){yp.cs=YC_SIZE; yp.left=0;} continue;
        case YC_END: return -1; /* the JSON ended and no url was found */
        default: break;
        }
        if(ytp_json(c))return 1;
        if(yp.chunked&&!--yp.left)yp.cs=YC_DATA_CR;
    }
    return 0;
}
