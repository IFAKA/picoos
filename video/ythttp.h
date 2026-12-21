/* YouTube's JSON API without a computer: the request, and the answer read as it arrives (60 KB to 700 KB does not fit in
 * memory): the HTTP head, then the body, un-chunked, one byte at a time to a function. Plain C with no SDK: the Mac tests it. */
#include <stdio.h>
#include <string.h>
static const char yth_host[]="www.youtube.com";
enum {YH_STATUS,YH_LINES,YH_BODY};                                     /* the head: first line, other lines, then the body */
enum {YC_SIZE,YC_EXT,YC_SIZE_LF,YC_DATA,YC_DATA_CR,YC_DATA_LF,YC_END}; /* chunk framing */
static struct {unsigned char head,chunked,cs; char line[40]; unsigned line_len,left;} yh;
static void yth_reset(void){ memset(&yh,0,sizeof yh); }
/* POST path with a JSON body as the Android VR app sends it (the one client that gives plain addresses, as in the Morphe patches) */
static int yth_post(char *buf,unsigned n,const char *path,const char *fields,int phone){ /* phone: the plain Android app, which YouTube trusts for more videos than the headset */
    char body[640];
    int b=snprintf(body,sizeof body,"{%s\"contentCheckOk\":true,\"racyCheckOk\":true,\"context\":{\"client\":"
        "%s}}}",fields,phone?"{\"clientName\":\"ANDROID\",\"clientVersion\":\"20.10.38\",\"hl\":\"en\",\"androidSdkVersion\":30,\"osName\":\"Android\",\"osVersion\":\"11\""
        :"{\"clientName\":\"ANDROID_VR\",\"clientVersion\":\"1.64.34\",\"hl\":\"en\",\"deviceMake\":\"Pico\",\"deviceModel\":\"A8110\",\"osName\":\"Android\",\"osVersion\":\"10\",\"androidSdkVersion\":29");
    if(b<=0||(unsigned)b>=sizeof body)return 0;
    int r=snprintf(buf,n,"POST %s HTTP/1.1\r\nHost: %s\r\n"
        "User-Agent: %s\r\n"
        "Content-Type: application/json\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",path,yth_host,phone?"com.google.android.youtube/20.10.38 (Linux; U; Android 11) gzip":"com.google.android.apps.youtube.vr.pico/1.64.34 (Linux; U; Android 10; A8110 Build/5.13.7) gzip",b,body);
    return r>0&&(unsigned)r<n?r:0;
}
static int yth_line(void){ /* a finished head line: 0 = fine, -1 = not a 200 */
    unsigned n=yh.line_len<sizeof yh.line?yh.line_len:sizeof yh.line;
    if(yh.head==YH_STATUS)return n>=12&&!memcmp(yh.line+9,"200",3)?0:-1;
    static const char te[]="transfer-encoding:";
    unsigned i=0; while(i<sizeof te-1&&i<n&&(yh.line[i]|32)==te[i])i++;
    if(i==sizeof te-1)for(unsigned j=i;j+7<=n;j++)if(!memcmp(yh.line+j,"chunked",7))yh.chunked=1;
    return 0;
}
/* body(c) returns 1 when it has all it wants. 1 = done, 0 = more bytes please, -1 = refused, broken or ended without */
static int yth_feed(const unsigned char *p,unsigned n,int (*body)(unsigned char)){
    for(;n;p++,n--){
        unsigned char c=*p;
        if(yh.head!=YH_BODY){
            if(c=='\n'){
                if(yh.head==YH_LINES&&yh.line_len==0){yh.head=YH_BODY; yh.cs=yh.chunked?YC_SIZE:YC_DATA; yh.left=0; continue;}
                if(yth_line())return -1;
                yh.head=YH_LINES; yh.line_len=0;
            }else if(c!='\r'){ if(yh.line_len<sizeof yh.line)yh.line[yh.line_len]=c; yh.line_len++; }
            continue;
        }
        switch(yh.cs){
        case YC_SIZE:
            if(c>='0'&&c<='9')yh.left=yh.left<<4|(c-'0');
            else if((c|32)>='a'&&(c|32)<='f')yh.left=yh.left<<4|((c|32)-'a'+10);
            else if(c=='\r')yh.cs=YC_SIZE_LF;
            else yh.cs=YC_EXT;
            continue;
        case YC_EXT: if(c=='\r')yh.cs=YC_SIZE_LF; continue;
        case YC_SIZE_LF: if(c=='\n')yh.cs=yh.left?YC_DATA:YC_END; continue;
        case YC_DATA_CR: if(c=='\r')yh.cs=YC_DATA_LF; continue;
        case YC_DATA_LF: if(c=='\n'){yh.cs=YC_SIZE; yh.left=0;} continue;
        case YC_END: return -1; /* the JSON ended and it was not found */
        default: break;
        }
        if(body(c))return 1;
        if(yh.chunked&&!--yh.left)yh.cs=YC_DATA_CR;
    }
    return 0;
}
