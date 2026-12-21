/* Pico only: join Wi-Fi, fetch the video named at URL_AT over HTTPS, store it as H.264 in flash. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "lwip/dns.h"
#include "lwip/altcp_tls.h"
#include "mbedtls/ssl.h"
#include "store.h"
#include "root_ca.h"

#define RING 65536u
static unsigned char *ring; static unsigned rd,wr; static int up,gone;
static struct altcp_pcb *pcb;
static unsigned char page[FLASH_PAGE_SIZE]; static unsigned stored,kept;

static void erase(unsigned at,unsigned n){uint32_t i=save_and_disable_interrupts(); flash_range_erase(at,n); restore_interrupts(i);}
static void program(unsigned at,const unsigned char *d){uint32_t i=save_and_disable_interrupts(); flash_range_program(at,d,FLASH_PAGE_SIZE); restore_interrupts(i);}
static void end(const char *why){ /* leave the reason on screen, do not try again by itself */
    erase(URL_AT,FLASH_SECTOR_SIZE); lcd_bar(1,1,0xF800);
    for(int i=0;i<8;i++){printf("download failed: %s\n",why); sleep_ms(1000); check_quit();}
    back_to_os();
}

static err_t received(void *a,struct altcp_pcb *c,struct pbuf *p,err_t e){
    if(!p){gone=1; return ERR_OK;}
    if(p->tot_len>RING-(wr-rd))return ERR_MEM; /* kept by lwIP and offered again */
    for(struct pbuf *q=p;q;q=q->next){const unsigned char *s=q->payload; for(unsigned i=0;i<q->len;i++)ring[wr++%RING]=s[i];}
    pbuf_free(p); return ERR_OK;
}
static err_t connected(void *a,struct altcp_pcb *c,err_t e){up=1; return ERR_OK;}
static void broken(void *a,err_t e){gone=1; pcb=NULL; printf("connection error %d\n",e);}
static void resolved(const char *n,const ip_addr_t *ip,void *a){if(ip){*(ip_addr_t*)a=*ip; up=2;}else gone=1;}

static int get(void *dst,unsigned n){
    unsigned char *d=dst; absolute_time_t limit=make_timeout_time_ms(20000);
    while(n){
        unsigned have=wr-rd;
        if(!have){ check_quit(); if(gone||time_reached(limit))return 0; cyw43_arch_poll(); continue; }
        unsigned k=have<n?have:n; if(k>4096)k=4096;
        for(unsigned i=0;i<k;i++)*d++=ring[rd++%RING];
        if(pcb)altcp_recved(pcb,k);
        n-=k; limit=make_timeout_time_ms(20000);
    }
    cyw43_arch_poll();
    return 1;
}
static int put(const void *src,unsigned n){
    const unsigned char *s=src;
    while(n--){
        if(VIDEO_AT+4096+stored>=VIDEO_END)return 0;
        page[stored%FLASH_PAGE_SIZE]=*s++;
        if(!(++stored%FLASH_PAGE_SIZE)){
            program(VIDEO_AT+4096+stored-FLASH_PAGE_SIZE,page);
            if(!(stored&0x3FFF)){lcd_bar(stored,VIDEO_END-VIDEO_AT-4096,0x07E0); printf("saved %u KB\n",stored/1024);}
        }
    }
    return 1;
}
static void keep(void){kept=stored;}
#include "demux.h"

void download(void){
    const char *url=(const char*)IN_FLASH(URL_AT)+4;
    const unsigned char *net=IN_FLASH(NET_AT_OFF);
    char ssid[33]={0},pass[65]={0},host[128]={0};
    uint32_t magic; memcpy(&magic,net,4);
    if(magic!=0x3154454e)end("no Wi-Fi saved by picoos");
    memcpy(ssid,net+12,32); memcpy(pass,net+12+33,64);
    const char *slash=memcmp(url,"https://",8)?NULL:strchr(url+8,'/');
    if(!slash||slash-url-8>=sizeof host||strnlen(url,3500)>=3500)end("bad address");
    memcpy(host,url+8,slash-url-8);

    lcd_bar(0,1,0);
    erase(VIDEO_AT,VIDEO_END-VIDEO_AT);
    if(cyw43_arch_init())end("radio");
    cyw43_arch_enable_sta_mode();
    printf("joining %s\n",ssid);
    if(cyw43_arch_wifi_connect_timeout_ms(ssid,pass[0]?pass:NULL,pass[0]?CYW43_AUTH_WPA2_MIXED_PSK:CYW43_AUTH_OPEN,30000))end("Wi-Fi");
    cyw43_wifi_pm(&cyw43_state,CYW43_NONE_PM);
    ring=malloc(RING); if(!ring)end("memory");

    ip_addr_t ip; err_t e=dns_gethostbyname(host,&ip,resolved,&ip);
    if(e==ERR_OK)up=2; else if(e!=ERR_INPROGRESS)end("name lookup");
    absolute_time_t limit=make_timeout_time_ms(15000);
    while(up!=2){cyw43_arch_poll(); if(gone||time_reached(limit))end("name lookup");}

    struct altcp_tls_config *cfg=altcp_tls_create_config_client((const u8_t*)root_ca,sizeof root_ca);
    if(!cfg||!(pcb=altcp_tls_new(cfg,IPADDR_TYPE_V4)))end("TLS setup");
    mbedtls_ssl_set_hostname(altcp_tls_context(pcb),host);
    altcp_recv(pcb,received); altcp_err(pcb,broken);
    if(altcp_connect(pcb,&ip,443,connected))end("connect");
    limit=make_timeout_time_ms(20000);
    while(up!=1){cyw43_arch_poll(); if(gone||time_reached(limit))end("connect");}

    char *req=malloc(4096),*head=malloc(2048); if(!req||!head)end("memory");
    int n=snprintf(req,4096,"GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: pico\r\nRange: bytes=0-%u\r\nConnection: close\r\n\r\n",slash,host,VIDEO_END-VIDEO_AT-1);
    if(n>=4096||altcp_write(pcb,req,n,TCP_WRITE_FLAG_COPY)||altcp_output(pcb))end("send");

    unsigned h=0;
    while(h<4||memcmp(head+h-4,"\r\n\r\n",4)){ if(h>=2047||!get(head+h,1))end("no answer"); h++; }
    printf("%.*s\n",(int)strcspn(head,"\r"),head);
    if(memcmp(head+9,"20",2))end("server said no");

    absolute_time_t t0=get_absolute_time();
    demux();
    if(kept<1024)end("not a video");
    if(stored%FLASH_PAGE_SIZE)program(VIDEO_AT+4096+stored-stored%FLASH_PAGE_SIZE,page);
    memset(page,0xFF,sizeof page); memcpy(page,"VID1",4); memcpy(page+4,&kept,4); program(VIDEO_AT,page);
    printf("got %u KB in %u s\n",kept/1024,(unsigned)(absolute_time_diff_us(t0,get_absolute_time())/1000000));
    erase(URL_AT,FLASH_SECTOR_SIZE);
    watchdog_hw->scratch[0]=PLAY_MAGIC; /* start the player again, to play */
    watchdog_reboot(0,0,500); for(;;)tight_loop_contents();
}

#include "mbedtls/platform_time.h"
mbedtls_ms_time_t mbedtls_ms_time(void){return to_ms_since_boot(get_absolute_time());} /* only used to age sessions */
