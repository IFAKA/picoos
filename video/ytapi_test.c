/* Mac check: cc -Wall -Wextra -fsanitize=address,undefined ytplayer_test.c -o /tmp/y && /tmp/y [player.json]
 * With a file (the real answer of /player) it prints the url found for itag 160, else only the built-in cases run. */
#include <stdio.h>
#include <stdlib.h>
#include "ythttp.h"
#include "ytjson.h"
#include "ytplayer.h"
#include "ytsearch.h"
static int fails;
static char *search; static int page; /* set: run the search parser, writing its rows there */
/* wrap json in an HTTP head (chunked or not), cut into random chunks, feed in random pieces; returns ytp_feed's last answer */
static int run(const char *head,const char *json,int chunked,unsigned seed){
    size_t n=strlen(json),cap=n*2+4096,w=0; unsigned char *buf=malloc(cap); srand(seed);
    w+=(size_t)snprintf((char*)buf,cap,"%s\r\n",head);
    if(chunked){
        for(size_t i=0;i<n;){ size_t k=1+rand()%(n-i<1500?n-i:1500); w+=(size_t)snprintf((char*)buf+w,cap-w,"%zx\r\n",k); memcpy(buf+w,json+i,k); w+=k; memcpy(buf+w,"\r\n",2); w+=2; i+=k; }
        memcpy(buf+w,"0\r\n\r\n",5); w+=5;
    }else{ memcpy(buf+w,json,n); w+=n; }
    if(search)yts_start(search,4096,page); else ytp_reset();
    int r=0;
    for(size_t i=0;i<w&&r==0;){ size_t k=1+rand()%97; if(k>w-i)k=w-i; r=search?yts_feed(buf+i,(unsigned)k):ytp_feed(buf+i,(unsigned)k); i+=k; }
    free(buf); return r;
}
static void expect(const char *name,const char *head,const char *json,int chunked,int want,const char *url){
    for(unsigned seed=1;seed<=40;seed++){
        int r=run(head,json,chunked,seed);
        if(r!=want||(want==1&&strcmp(ytp_url,url))){printf("FAIL %s seed %u: got %d '%s'\n",name,seed,r,ytp_url); fails++; return;}
    }
    printf("ok   %s\n",name);
}
int main(int argc,char **argv){
    const char *ok="HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Type: application/json\r\n";
    const char *plain="HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n";
    const char *j1="{\"playabilityStatus\":{\"status\":\"OK\"},\"videoDetails\":{\"thumbnail\":{\"thumbnails\":[{\"url\":\"http://x/t.jpg\",\"width\":1}]}},"
        "\"streamingData\":{\"formats\":[{\"itag\":18,\"url\":\"https://a/18\"}],\"adaptiveFormats\":["
        "{\"itag\":133,\"url\":\"https://a/133\",\"initRange\":{\"start\":\"0\",\"end\":\"739\"}},"
        "{\"itag\":160,\"url\":\"https://r1.example/videoplayback?a=1\\u0026b=2\\u0026c=x%2Fy\\/z\",\"mimeType\":\"video/mp4; codecs=\\\"avc1.4d400b\\\"\",\"initRange\":{\"start\":\"0\",\"end\":\"739\"}},"
        "{\"itag\":139,\"url\":\"https://a/139\"}]}}";
    const char *j2="{\"streamingData\":{\"adaptiveFormats\":[{\"url\":\"https://a/133\",\"itag\":133},{\"bitrate\":123,\"url\":\"https://r1/160\",\"itag\":160,\"x\":{\"url\":\"nested\"}}]}}";
    const char *j3="{\"streamingData\":{\"adaptiveFormats\":[{\"itag\":133,\"url\":\"https://a/133\"},{\"itag\":139,\"url\":\"https://a/139\"}]}}";
    const char *j4="{\"streamingData\":{\"adaptiveFormats\":[{\"itag\":160}, {\"itag\":139,\"url\":\"https://a/139\"}]}}";
    expect("chunked, unicode escapes, nested objects",ok,j1,1,1,"https://r1.example/videoplayback?a=1&b=2&c=x%2Fy/z");
    expect("not chunked",plain,j1,0,1,"https://r1.example/videoplayback?a=1&b=2&c=x%2Fy/z");
    expect("url before itag, nested url ignored",ok,j2,1,1,"https://r1/160");
    expect("no itag 160: not found",ok,j3,1,-1,"");
    expect("itag 160 without a url, next object's url not taken",ok,j4,1,-1,"");
    expect("HTTP 403",  "HTTP/1.1 403 Forbidden\r\nContent-Type: x\r\n",j1,1,-1,"");
    char req[1024]; int n=ytp_request(req,sizeof req,"dQw4w9WgXcQ");
    if(n<=0||!strstr(req,"\"videoId\":\"dQw4w9WgXcQ\"")||!strstr(req,"POST /youtubei/v1/player")){printf("FAIL request\n"); fails++;} else printf("ok   request (%d bytes)\n",n);
    n=yts_request(req,sizeof req,"say \"hi\" \\ x"); if(n<=0||!strstr(req,"\"query\":\"say \\\"hi\\\" \\\\ x\"")||!strstr(req,"/youtubei/v1/search")){printf("FAIL search request\n"); fails++;} else printf("ok   search request\n");
    if(ytp_request(req,40,"dQw4w9WgXcQ")){printf("FAIL request must not overflow\n"); fails++;}
    if(argc>1){
        FILE *f=fopen(argv[1],"rb"); if(!f){perror(argv[1]); return 2;}
        fseek(f,0,SEEK_END); long sz=ftell(f); rewind(f); char *json=malloc(sz+1); if(fread(json,1,sz,f)!=(size_t)sz)return 2; json[sz]=0; fclose(f);
        int r=run(ok,json,1,7); printf("real file (%ld bytes): %d\n%s\n",sz,r,r==1?ytp_url:""); if(r!=1)fails++;
    }
    { /* search: rows for page 0 and page 1 from a small answer, then the real one */
        static char rows[4096]; search=rows;
        const char *s1="{\"contents\":[{\"compactVideoRenderer\":{\"videoId\":\"AAAAAAAAAAA\",\"title\":{\"runs\":[{\"text\":\"One \\ud83d\\udcda two\"},{\"text\":\" three\"}]},"
            "\"lengthText\":{\"runs\":[{\"text\":\"3:21\"}],\"accessibility\":{\"label\":\"3 minutes\"}},\"viewCountText\":{\"runs\":[{\"text\":\"12,899\"}]}}},"
            "{\"compactVideoRenderer\":{\"videoId\":\"LIVELIVELIV\",\"title\":{\"runs\":[{\"text\":\"live\"}]},\"viewCountText\":{\"runs\":[{\"text\":\"5 watching\"}]}}},"
            "{\"compactVideoRenderer\":{\"title\":{\"runs\":[{\"text\":\"Q \\\"x\\\"\"}]},\"lengthText\":{\"runs\":[{\"text\":\"1:02:03\"}]},\"videoId\":\"B-_BBBBBBBB\"}}]}";
        page=0; int r=run(ok,s1,1,3); yts_finish();
        if(r!=-1||strcmp(rows,"    3:21 One two three\thttps://www.youtube.com/watch?v=AAAAAAAAAAA\n 1:02:03 Q \"x\"\thttps://www.youtube.com/watch?v=B-_BBBBBBBB\n")){printf("FAIL search small: %d\n%s",r,rows); fails++;}
        else printf("ok   search: titles joined, emoji dropped, live skipped, keys in any order\n");
        page=1; r=run(ok,s1,1,4); yts_finish(); if(rows[0]){printf("FAIL search page 1 must be empty: %s",rows); fails++;} else printf("ok   search page 1 of a short answer is empty\n");
        if(argc>2){
            FILE *f=fopen(argv[2],"rb"); if(!f){perror(argv[2]); return 2;}
            fseek(f,0,SEEK_END); long sz=ftell(f); rewind(f); char *json=malloc(sz+1); if(fread(json,1,sz,f)!=(size_t)sz)return 2; json[sz]=0; fclose(f);
            for(page=0;page<3;page++){ r=run(ok,json,1,9); int n=yts_finish(); printf("real search page %d (%ld bytes): %d, %d rows\n%s",page,sz,r,n,rows); if((page==0&&n!=8)||(page==2&&n))fails++; }
            free(json);
        }
        search=NULL;
    }
    printf(fails?"FAILED\n":"all ok\n"); return fails!=0;
}
