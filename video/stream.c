/* Pico only: join Wi-Fi and stream the video named at URL_AT over HTTPS into a small ring, while it plays.
 * Core 0 owns the network (stream_open, stream_poll); core 1 takes the bytes with stream_get. Nothing is stored. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "lwip/dns.h"
#include "lwip/altcp_tls.h"
#include "mbedtls/ssl.h"
#include "store.h"
#include "root_ca.h"
static char url[2400],host[128]; static const char *path; /* the address: first the video's page, then where its bytes are */
#define YTP_BUF url
#include "ythttp.h"
#include "ytjson.h"
#include "ytplayer.h"
#include "ytsearch.h"
#include "hardware/watchdog.h"

#define RING 24576u /* more than TCP_WND: only consumed bytes are acknowledged, so it cannot overflow */
_Static_assert(RING>=TCP_WND,"ring smaller than the TCP window");
static unsigned char ring[RING]; static volatile unsigned rd,wr; static unsigned acked;
static volatile int over; /* no more bytes will come */
volatile int want; /* core 0 asks core 1 to stop reading: a jump is coming */
static struct altcp_pcb *pcb; static struct altcp_tls_config *cfg; static ip_addr_t ip; static int found;
_Static_assert(sizeof url==YTP_URL,"url buffer");
#define searchrows ((char*)ring) /* the list: as long as picoos keeps it; the ring is free until a video streams, so it holds this too */
static int resolving,yres; /* 1 asking /player for the address of video vid, 2 asking /search for query; yres: 1 got it, -1 failed */
static char vid[12],query[100]; static int qpage;
static char head[1536]; static unsigned hlen; static int body,tries;
static unsigned got,total; static absolute_time_t heard; unsigned stream_reconnects,spins,spun,memfull;

static void end(const char *why){ /* leave the reason on screen for 3 s, then back to the list (or picoos) */
    lcd_bar(1,1,0xF800); status(why);
    for(int i=0;i<3;i++){printf("video failed: %s\n",why); sleep_ms(1000); check_quit();}
    back_after_error();
}
static void drop(void){
    if(!pcb)return;
    altcp_recv(pcb,NULL); altcp_err(pcb,NULL);
    if(altcp_close(pcb))altcp_abort(pcb);
    pcb=NULL;
}
static unsigned header(const char *name){ /* a number from the answer's headers, 0 if not there */
    size_t n=strlen(name);
    for(const char *p=head;(p=strchr(p,'\n'));) if(!strncasecmp(++p,name,n))return strtoul(p+n,NULL,10);
    return 0;
}
static err_t received(void *a,struct altcp_pcb *c,struct pbuf *p,err_t e){
    if(!p){altcp_recv(c,NULL); altcp_err(c,NULL); pcb=NULL; if(altcp_close(c)){altcp_abort(c); return ERR_ABRT;} return ERR_OK;}
    if(resolving){
        for(struct pbuf *q=p;q&&!yres;q=q->next) yres=resolving==1?ytp_feed(q->payload,q->len):yts_feed(q->payload,q->len);
        altcp_recved(c,p->tot_len); pbuf_free(p); heard=get_absolute_time(); return ERR_OK;
    }
    if(body&&p->tot_len>RING-(wr-rd)){ /* a whole TLS record at once: wait for the decoder to eat room (ERR_MEM would only be retried when more data comes, a stall) */
        absolute_time_t limit=make_timeout_time_ms(4000); uint64_t t=time_us_64(); spins++;
        while(p->tot_len>RING-(wr-rd)&&!want&&!time_reached(limit)) tight_loop_contents();
        spun+=(unsigned)((time_us_64()-t)/1000);
        if(p->tot_len>RING-(wr-rd)){memfull++; return ERR_MEM;}
    }
    heard=get_absolute_time(); unsigned skipped=0;
    for(struct pbuf *q=p;q;q=q->next){
        const unsigned char *s=q->payload;
        for(unsigned i=0;i<q->len;i++){
            if(body){ring[wr%RING]=s[i]; __dmb(); wr++; got++; continue;}
            if(hlen>=sizeof head-1)end("answer too long");
            head[hlen++]=s[i]; skipped++;
            if(hlen<4||memcmp(head+hlen-4,"\r\n\r\n",4))continue;
            head[hlen]=0; printf("%.*s\n",(int)strcspn(head,"\r"),head);
            if(hlen<12||memcmp(head+9,"20",2)||(got&&head[11]!='6'))end("server said no");
            unsigned len=header("Content-Length:"); if(!len)end("no length");
            total=got+len; body=1;
        }
    }
    if(skipped)altcp_recved(c,skipped);
    pbuf_free(p); __sev(); return ERR_OK;
}
static err_t connected(void *a,struct altcp_pcb *c,err_t e){
    char *req=malloc(4096); if(!req)end("memory");
    int n=resolving==1?ytp_request(req,4096,vid):resolving==2?yts_request(req,4096,query):snprintf(req,4096,"GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: pico\r\nRange: bytes=%u-\r\nConnection: close\r\n\r\n",path,host,got);
    int bad=n<=0||n>=4096||altcp_write(c,req,n,TCP_WRITE_FLAG_COPY)||altcp_output(c);
    free(req); if(bad)end("send");
    return ERR_OK;
}
static void broken(void *a,err_t e){pcb=NULL; printf("connection error %d\n",e);}
static void resolved(const char *n,const ip_addr_t *i,void *a){if(i){ip=*i; found=1;}else found=-1;}
static void start(void){ /* ask for everything from byte `got` on */
    hlen=0; body=0; acked=wr; heard=get_absolute_time();
    if(!(pcb=altcp_tls_new(cfg,IPADDR_TYPE_V4)))end("TLS setup");
    mbedtls_ssl_set_hostname(altcp_tls_context(pcb),host);
    altcp_recv(pcb,received); altcp_err(pcb,broken);
    if(altcp_connect(pcb,&ip,443,connected))end("connect");
}
void stream_poll(void){
    cyw43_arch_poll();
    int n=(int)(rd-acked); /* negative: still reading what an earlier connection brought */
    if(n>0){if(pcb)altcp_recved(pcb,n); acked+=n;}
    if(over)return;
    if(body&&got>=total){over=1; drop(); __sev(); return;}
    if(pcb&&absolute_time_diff_us(heard,get_absolute_time())<5000000)return;
    static unsigned from; /* five tries in a row that bring nothing: give up */
    if(got>from)tries=0;
    from=got;
    if(++tries>5)end("connection lost");
    int32_t rssi=0; cyw43_wifi_get_rssi(&cyw43_state,&rssi);
    stream_reconnects++; printf("connecting again at %u KB (ring %u, ring waits %u for %u ms, refused %u, pcb %d, signal %d dBm, link %d)\n",got/1024,wr-rd,spins,spun,memfull,pcb!=NULL,(int)rssi,cyw43_tcpip_link_status(&cyw43_state,CYW43_ITF_STA));
    drop(); start();
}
void stream_idle(void){heard=get_absolute_time(); tries=0;}
void stream_seek(unsigned byte){
    drop(); rd=wr; got=byte; over=0; tries=0; start();
}
int stream_get(void *dst,unsigned n){ /* core 1; 0 = the video ended */
    unsigned char *d=dst;
    while(n){
        if(want)return 0;
        unsigned have=wr-rd;
        if(!have){ if(over&&wr==rd)return 0; __wfe(); continue; }
        __dmb();
        unsigned k=have<n?have:n;
        for(unsigned i=0;i<k;i++)d[i]=ring[(rd+i)%RING];
        __dmb(); rd+=k; d+=k; n-=k;
    }
    return 1;
}
static void split(void){ /* host and path of url */
    const char *slash=memcmp(url,"https://",8)?NULL:strchr(url+8,'/');
    if(!slash||slash-url-8>=sizeof host)end("bad address");
    memcpy(host,url+8,slash-url-8); host[slash-url-8]=0; path=slash;
}
static void lookup(void){ /* the address of host */
    found=0;
    err_t e=dns_gethostbyname(host,&ip,resolved,NULL);
    if(e==ERR_OK)found=1; else if(e!=ERR_INPROGRESS)end("name lookup");
    absolute_time_t limit=make_timeout_time_ms(15000);
    while(found!=1){cyw43_arch_poll(); if(found<0||time_reached(limit))end("name lookup");}
}
static void save_list(void){ /* what picoos shows again: "RET2", the page digit, the words, then the rows one page on */
    static unsigned char head[FLASH_PAGE_SIZE]; unsigned char *rows=ring+2048; const unsigned rowsize=2*FLASH_PAGE_SIZE*4; /* the ring again: past the list */
    unsigned ll=strlen(ys.out); if(ll>=rowsize)end("list too long");
    memset(head,0,sizeof head); memcpy(head,"RET2",4); head[4]='0'+qpage; strcpy((char*)head+5,query);
    memset(rows,0xFF,rowsize); memcpy(rows,ys.out,ll+1);
    const unsigned char *old=(const unsigned char*)(XIP_BASE+RET_AT); const unsigned cap=FLASH_SECTOR_SIZE-FLASH_PAGE_SIZE-8;
    if(qpage&&ll<cap&&!memcmp(old,"RET2",4)&&!strcmp((const char*)old+5,query)){ /* the pages saved before stay, nearest first: paging back and forth needs no new search */
        struct {const char *t; unsigned len; int d;} r[10]; int n=0; const char *e=(const char*)old+FLASH_SECTOR_SIZE,*t=(const char*)old+FLASH_PAGE_SIZE; int d=old[4]-'0';
        while(n<10&&t<e){
            const char *z=memchr(t,0,e-t); if(!z)break;
            const char *m=memchr(t,1,z-t);
            r[n].t=t; r[n].len=(unsigned)((m?m:z)-t); r[n].d=d; n++;
            if(!m||m+2>z)break;
            d=m[1]-'0'; t=m+2;
        }
        for(int dist=1;dist<10;dist++)for(int i=0;i<n;i++){
            if(r[i].d<0||r[i].d>9||r[i].d==qpage||abs(r[i].d-qpage)!=dist||ll+r[i].len+3>cap)continue;
            rows[ll++]=1; rows[ll++]=(unsigned char)('0'+r[i].d); memcpy(rows+ll,r[i].t,r[i].len); ll+=r[i].len; rows[ll]=0;
        }
    }
    uint32_t irq=save_and_disable_interrupts();
    flash_range_erase(RET_AT,FLASH_SECTOR_SIZE);
    flash_range_program(RET_AT,head,sizeof head);
    flash_range_program(RET_AT+FLASH_PAGE_SIZE,rows,(ll/FLASH_PAGE_SIZE+1)*FLASH_PAGE_SIZE);
    restore_interrupts(irq);
}
static void resolve(void){ /* ask /player for the url of the video (it replaces url, then host and path point into it), or /search for a page of the list */
    status(resolving==1?"ASKING YOUTUBE":"SEARCHING"); if(resolving==1)ytp_reset(); start();
    absolute_time_t limit=make_timeout_time_ms(30000);
    while(!yres){
        cyw43_arch_poll(); check_quit();
        if(!pcb||time_reached(limit))break;
    }
    drop();
    if(resolving==2){ /* the page full, or the answer over: whatever rows came are the page. None: an empty list says "nothing more" */
        if(yres<0&&!ys.lines&&!qpage)end("nothing found");
        yts_finish(); save_list(); watchdog_hw->scratch[1]=RET_MAGIC; back_to_os();
    }
    if(yres!=1)end(yres<0?"YouTube said no":"no answer from YouTube");
    resolving=0; split(); printf("address found\n");
}
void stream_open(void){
    const char *saved=(const char*)IN_FLASH(URL_AT)+4;
    const unsigned char *net=IN_FLASH(NET_AT_OFF);
    char ssid[33]={0},pass[65]={0};
    uint32_t magic; memcpy(&magic,net,4);
    if(magic!=0x3154454e)end("no Wi-Fi saved by picoos");
    memcpy(ssid,net+12,32); memcpy(pass,net+12+33,64);
    int searching=!memcmp(IN_FLASH(URL_AT),"SRC1",4);
    if(searching){ /* "SRC1", the page digit, the words */
        if(strnlen(saved+1,sizeof query)>=sizeof query)end("no words");
        qpage=saved[0]-'0'; strcpy(query,saved+1); url[0]=0;
    }else if(memcmp(IN_FLASH(URL_AT),"URL1",4)||strnlen(saved,sizeof url)>=sizeof url)end("no address");
    else strcpy(url,saved);
    uint32_t irq=save_and_disable_interrupts(); flash_range_erase(URL_AT,FLASH_SECTOR_SIZE); restore_interrupts(irq); /* one try per `yt` */
    static const char watch[]="https://www.youtube.com/watch?v="; /* no address yet: ask YouTube for it, here */
    if(searching){resolving=2; strcpy(host,yth_host); path=yts_path;}
    else if(!strncmp(url,watch,sizeof watch-1)){
        if(strnlen(url+sizeof watch-1,12)<11)end("bad address");
        memcpy(vid,url+sizeof watch-1,11); resolving=1;
        strcpy(host,yth_host); path=ytp_path;
    }else split();
    lcd_bar(0,1,0); status("JOINING WI-FI");
    if(cyw43_arch_init())end("radio");
    cyw43_arch_enable_sta_mode();
    printf("joining %s\n",ssid);
    int bad=1; /* right after the reboot the router may still hold the old link: a failed join is tried again */
    for(int i=0;i<4&&bad;i++){
        bad=cyw43_arch_wifi_connect_timeout_ms(ssid,pass[0]?pass:NULL,pass[0]?CYW43_AUTH_WPA2_MIXED_PSK:CYW43_AUTH_OPEN,15000);
        if(bad)sleep_ms(1000);
    }
    if(bad)end("Wi-Fi");
    cyw43_wifi_pm(&cyw43_state,CYW43_NONE_PM); status("FINDING VIDEO");

    cfg=altcp_tls_create_config_client((const u8_t*)root_ca,sizeof root_ca);
    if(!cfg)end("TLS setup");
    lookup();
    if(resolving){if(resolving==2)yts_start(searchrows,1200,qpage); resolve(); status("FINDING VIDEO"); lookup();}
    start();
    status("LOADING VIDEO");
    while(!body){stream_poll(); check_quit();} /* the handshake needs the most memory: do it before the decoder */
}

#include "mbedtls/platform_time.h"
mbedtls_ms_time_t mbedtls_ms_time(void){return to_ms_since_boot(get_absolute_time());} /* only used to age sessions */
