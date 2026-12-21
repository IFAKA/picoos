/* Pico only: core 1 decodes H.264 as it arrives, core 0 fetches it, turns it into colour pixels and feeds the screen by DMA. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <malloc.h>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/clocks.h"
#include "hardware/vreg.h"
#include "hardware/spi.h"
#include "hardware/dma.h"
#include "hardware/sync.h"
#include "ih264_typedefs.h"
#include "iv.h"
#include "ivd.h"
#include "ih264d.h"
#include "lcd.h"
#include <string.h>
#include "store.h"
#include "../src/font5x7.h"
extern volatile int want;
static int can_return; /* picoos has a list to show again */
static void back_to_list(void);
#include "hardware/watchdog.h"
static void back_to_list(void){watchdog_hw->scratch[1]=RET_MAGIC; back_to_os();}

#define CS 17
#define SCK 18
#define MOSI 19
#define DC 20
#define RST 21
#define BL 22
void lcd_io_sleep(int ms){sleep_ms(ms);}
void lcd_io_reset(void){gpio_put(RST,1);sleep_ms(10);gpio_put(RST,0);sleep_ms(20);gpio_put(RST,1);sleep_ms(150);}
void lcd_io_cmd(uint8_t cmd,const uint8_t *d,size_t n){
    gpio_put(CS,0);gpio_put(DC,0);spi_write_blocking(spi0,&cmd,1);gpio_put(DC,1);
    if(n)spi_write_blocking(spi0,d,n);
    gpio_put(CS,1);
}

/* one decoded frame handed from core 1 to core 0; it stays in the decoder's own picture buffer */
static const uint8_t *volatile fy,*volatile fuv; static volatile int fys,fuvs,fw,fh,full; static volatile unsigned fdue,due;
int app_frame(const UWORD8 *y,const UWORD8 *uv,int ys,int uvs,int w,int h){
    while(full)__wfe(); /* the screen has not finished the previous one */
    fy=y;fuv=uv;fys=ys;fuvs=uvs;fw=w;fh=h;fdue=due; __dmb(); full=1; __sev();
    return 1;
}
/* The decoder's four 256x144 pictures are one 216 KB block. It is set aside here, because by the time
   the decoder asks, Wi-Fi and TLS have left the free memory in pieces. */
#define PICTURES 221184
static unsigned char pictures[PICTURES] __attribute__((aligned(128)));
static void *al(void *c,WORD32 a,WORD32 n){
    if(n>PICTURES/2&&n<=PICTURES)return pictures;
    void *p=memalign(16,n);
    if(!p){struct mallinfo mi=mallinfo(); printf("video failed: out of memory (%d bytes asked, %d free in pieces)\n",(int)n,mi.fordblks); sleep_ms(8000); back_after_error();}
    return p;
}
static void fr(void *c,void *p){if(p!=pictures)free(p);}
static volatile unsigned errs;
static unsigned fpos; /* how far the file has been read */
static int get(void *p,unsigned n){fpos+=n; return stream_get(p,n);}
static int put(const void *p,unsigned n);
static void keep(void);
#include "demux.h"
/* One NAL unit is held until the next picture starts: only then is it known how many B pictures show before it. */
#define NAL_MAX 14336
static unsigned char nal[NAL_MAX]; static unsigned len,seen,after; static int fresh,left_out; static iv_obj_t *dec;
static void emit(void){
    if(!len)return;
    int type=nal[4]&31;
    if(type==1||type==5){due=seen+after; seen+=1+after; after=0;}
    ivd_video_decode_ip_t di={0}; ivd_video_decode_op_t dp={0};
    di.u4_size=sizeof di; dp.u4_size=sizeof dp; di.e_cmd=IVD_CMD_VIDEO_DECODE; di.pv_stream_buffer=nal; di.u4_num_Bytes=len;
    static unsigned char dummy[4];
    di.s_out_buffer.u4_num_bufs=3;
    for(int i=0;i<3;i++){di.s_out_buffer.pu1_bufs[i]=dummy; di.s_out_buffer.u4_min_out_buf_size[i]=i?18432:73728;}
    if(ih264d_api_function(dec,&di,&dp))errs++;
    len=0;
}
static int put(const void *src,unsigned n){
    const unsigned char *s=src;
    if(s==start4){fresh=1; return 1;}
    if(fresh){
        fresh=0;
        left_out=(s[0]&31)==1&&!(s[0]&0x60); /* B picture: nothing is built from it, so leave it out */
        if(left_out)after++; else{emit(); memcpy(nal,start4,4); len=4;}
    }
    if(left_out)return 1;
    if(len+n>NAL_MAX){printf("picture too big\n"); return 0;}
    memcpy(nal+len,s,n); len+=n; return 1;
}
static void keep(void){}
static volatile int ended,parked; static volatile unsigned seekto,seekms;
static void configure(void){
    ivd_ctl_set_config_ip_t si={0}; ivd_ctl_set_config_op_t so={0}; si.u4_size=sizeof si; so.u4_size=sizeof so;
    /* out in the order decoded: with the B pictures left out that is the order shown, and it needs 2 buffers less */
    si.e_cmd=IVD_CMD_VIDEO_CTL; si.e_sub_cmd=IVD_CMD_CTL_SETPARAMS; si.e_vid_dec_mode=IVD_DECODE_FRAME; si.e_frm_skip_mode=IVD_SKIP_NONE; si.e_frm_out_mode=IVD_DECODE_FRAME_OUT;
    ih264d_api_function(dec,&si,&so);
}
static void decode(void){
    ih264d_create_ip_t ci={0}; ih264d_create_op_t co={0};
    ci.s_ivd_create_ip_t.u4_size=sizeof ci; ci.s_ivd_create_ip_t.e_cmd=IVD_CMD_CREATE;
    ci.s_ivd_create_ip_t.e_output_format=IV_YUV_420P; ci.s_ivd_create_ip_t.pf_aligned_alloc=al; ci.s_ivd_create_ip_t.pf_aligned_free=fr;
    co.s_ivd_create_op_t.u4_size=sizeof co;
    if(ih264d_api_function(0,&ci,&co)){printf("create fail\n");for(;;)__wfe();}
    iv_obj_t *h=co.s_ivd_create_op_t.pv_handle; h->pv_fxns=(void*)ih264d_api_function; h->u4_size=sizeof(iv_obj_t); dec=h;
    ih264d_ctl_set_num_cores_ip_t ni={sizeof ni,IVD_CMD_VIDEO_CTL,(IVD_CONTROL_API_COMMAND_TYPE_T)IH264D_CMD_CTL_SET_NUM_CORES,1}; ih264d_ctl_set_num_cores_op_t no={sizeof no}; ih264d_api_function(h,&ni,&no);
    configure();
    for(;;){
        demux();
        if(!want)break;
        len=0; fresh=0; left_out=0; after=0; /* a half-read picture is dropped */
        parked=1; __sev(); while(want)__wfe();
        ivd_ctl_reset_ip_t ri={0}; ivd_ctl_reset_op_t ro={0}; ri.u4_size=sizeof ri; ro.u4_size=sizeof ro; ri.e_cmd=IVD_CMD_VIDEO_CTL; ri.e_sub_cmd=IVD_CMD_CTL_RESET;
        ih264d_api_function(dec,&ri,&ro);
        configure();
        fpos=seekto; seen=(unsigned)(seekms*1000ull/frame_us); after=0;
        replay_sets();
    }
    emit();
    ended=1; __sev();
    for(;;)__wfe();
}

#define OW 288
#define OH 162
static uint16_t line[2][OW*2]; static int16_t ty[256],tv_r[256],tv_g[256],tu_g[256],tu_b[256]; static uint16_t xs[OW];
static inline int c8(int v){return v<0?0:v>255?255:v;}
static void __not_in_flash_func(show)(int dma){
    for(int y=0,b=0;y<OH;y+=2,b^=1){
        uint16_t *o=line[b];
        for(int k=0;k<2;k++){
            int sy=(y+k)*fh/OH; const uint8_t *py=fy+sy*fys,*puv=fuv+(sy>>1)*fuvs;
            for(int x=0;x<OW;x++){
                int sx=xs[x],l=ty[py[sx]],u=puv[sx&~1],v=puv[sx|1];
                int r=c8((l+tv_r[v])>>6),g=c8((l+tv_g[v]+tu_g[u])>>6),bl=c8((l+tu_b[u])>>6);
                *o++=__builtin_bswap16((uint16_t)((r>>3)<<11|(g>>2)<<5|bl>>3));
            }
        }
        dma_channel_wait_for_finish_blocking(dma);
        dma_channel_transfer_from_buffer_now(dma,line[b],OW*2*2);
    }
}
static void text(int x,int y,int sc,const char *t,int fg){ /* 5x7 letters, sc times bigger, on black */
    uint8_t px[6*2*8*2*2]; /* on the stack: 384 bytes only while writing a letter */
    for(;*t;t++,x+=6*sc){
        int c=*t,w=6*sc,h=8*sc,n=0; const uint8_t *g=font5x7[c<' '||c>'~'?0:c-' '];
        for(int r=0;r<h;r++)for(int k=0;k<w;k++){int on=k/sc<5&&r/sc<7&&(g[k/sc]>>(r/sc)&1); px[n++]=on?fg>>8:0; px[n++]=on?fg&255:0;}
        uint8_t cc[4]={x>>8,x,(x+w-1)>>8,(x+w-1)&255},rr[4]={y>>8,y,(y+h-1)>>8,(y+h-1)&255},wr=0x2C;
        lcd_io_cmd(0x2A,cc,4); lcd_io_cmd(0x2B,rr,4);
        gpio_put(CS,0);gpio_put(DC,0);spi_write_blocking(spi0,&wr,1);gpio_put(DC,1);
        spi_write_blocking(spi0,px,n); gpio_put(CS,1);
    }
}
void status(const char *t){ /* centred above the picture, 20 letters at most */
    char b[21]; snprintf(b,sizeof b,"%-20s",t); text(40,12,2,b,0xFFE0);
}
static uint32_t stack1[2048];
void lcd_bar(int done,int total,int colour){ /* progress along the bottom; colour 0 = clear the screen */
    int w=colour?(int)((long long)done*320/total):320,y=colour?220:0,h=colour?8:240;
    if(!w)return;
    uint8_t col[4]={0,0,(w-1)>>8,(w-1)&255},row[4]={0,y,0,y+h-1},wr=0x2C,px[2]={colour>>8,colour};
    lcd_io_cmd(0x2A,col,4); lcd_io_cmd(0x2B,row,4);
    gpio_put(CS,0);gpio_put(DC,0);spi_write_blocking(spi0,&wr,1);gpio_put(DC,1);
    for(int i=0;i<w*h;i++)spi_write_blocking(spi0,px,2);
    gpio_put(CS,1);
}
void back_after_error(void){if(can_return)back_to_list(); back_to_os();}
void back_to_os(void){
    watchdog_hw->scratch[0]=0; watchdog_reboot(0,0,100); for(;;)tight_loop_contents();
}
void check_quit(void){if(getchar_timeout_us(0)=='q')back_to_os();}
/* The bar along the bottom: where we are in the video (white), or that the picture waits for data (yellow). */
static uint64_t t0; static int stalled,hinted; static unsigned lastsec=~0u;
static void bar(unsigned ms,int colour){
    if(!totalms||ms>totalms){lcd_bar(1,1,colour); return;}
    lcd_bar(1,1,0x2104); lcd_bar(ms?ms:1,totalms,colour);
}
static unsigned shown_ms(void){return (unsigned)(fdue*(uint64_t)frame_us/1000);}
static void seek(int by){
    if(!segs)return;
    int at=(int)shown_ms()+by; if(at<0)at=0;
    unsigned i=0; while(i+1<segs&&(int)segms[i+1]<=at)i++;
    bar(segms[i],0xFFE0); status("JUMPING"); stalled=1;
    seekto=segoff[i]; seekms=segms[i]; full=0; __dmb(); want=1; __sev();
    while(!parked)stream_poll();
    stream_seek(seekto); full=0; t0=0; parked=0; __dmb(); want=0; __sev();
}
static void pause_play(void){
    uint64_t from=time_us_64();
    printf("\033]7777;p\007"); status("PAUSED");
    for(;;){
        stream_poll(); stream_idle();
        int c=getchar_timeout_us(0);
        if(c=='q')back_to_os();
        if(c=='b'&&can_return)back_to_list();
        if(c==' '||c=='k')break;
    }
    if(t0)t0+=time_us_64()-from;
    status("");
}
static void clock_line(void){ /* position / length, and the bar, once a second; the keys, once */
    unsigned ms=shown_ms(),sec=ms/1000;
    if(!hinted){hinted=1; text(16,230,1,can_return?"space pause   arrows jump   b list   q quit":"space pause   arrows jump   q quit",0x8410);}
    if(sec==lastsec)return;
    lastsec=sec; char b[21],t[21];
    if(totalms)snprintf(t,sizeof t,"%u:%02u / %u:%02u",sec/60,sec%60,totalms/60000,totalms/1000%60);
    else snprintf(t,sizeof t,"%u:%02u",sec/60,sec%60);
    snprintf(b,sizeof b,"%-20s",t); text(16,206,2,b,0xFFFF);
    if(totalms&&ms<=totalms)lcd_bar(ms?ms:1,totalms,0xFFFF);
}
static void keys(void){ /* space pauses; left and right jump 10 s, down and up 60 s; q stops */
    int c=getchar_timeout_us(0),by=0;
    if(c<0)return;
    if(c=='q')back_to_os();
    if(c=='b'&&can_return)back_to_list();
    if(c==' '||c=='k')pause_play();
    if(c=='j')by=-10000; else if(c=='l')by=10000;
    if(c==27&&getchar_timeout_us(2000)=='['){
        int e=getchar_timeout_us(2000);
        by=e=='D'?-10000:e=='C'?10000:e=='B'?-60000:e=='A'?60000:0;
    }
    if(by)seek(by);
}
int main(void){
    clock_configure(clk_peri,0,CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLK_SYS,clock_get_hz(clk_sys),clock_get_hz(clk_sys));
    stdio_init_all();
    spi_init(spi0,75000000); spi_set_format(spi0,8,SPI_CPOL_0,SPI_CPHA_0,SPI_MSB_FIRST);
    gpio_set_function(SCK,GPIO_FUNC_SPI); gpio_set_function(MOSI,GPIO_FUNC_SPI);
    const int pins[]={CS,DC,RST,BL}; for(int i=0;i<4;i++){gpio_init(pins[i]);gpio_put(pins[i],i<3);gpio_set_dir(pins[i],GPIO_OUT);}
    lcd_init(); lcd_bar(0,1,0); gpio_put(BL,1);
    sleep_ms(2500); /* let the Mac open USB first */
    can_return=!memcmp(IN_FLASH(RET_AT),"RET2",4);
    stream_open();
    int dma=dma_claim_unused_channel(true); dma_channel_config c=dma_channel_get_default_config(dma);
    channel_config_set_transfer_data_size(&c,DMA_SIZE_8); channel_config_set_dreq(&c,spi_get_dreq(spi0,true));
    dma_channel_configure(dma,&c,&spi_get_hw(spi0)->dr,0,0,false);
    for(int i=0;i<256;i++){ty[i]=(i-16)*75+32; tv_r[i]=(i-128)*102; tv_g[i]=(i-128)*-52; tu_g[i]=(i-128)*-25; tu_b[i]=(i-128)*129;}
    extern char __StackLimit,end; printf("free for decoder: %u KB\n",(unsigned)(&__StackLimit-&end)/1024);
    multicore_launch_core1_with_stack(decode,stack1,sizeof stack1);
    uint64_t mark=time_us_64(),stall_us=0; unsigned n=0,late=0,worst=0,total=0,stalls=0; /* report every 150 pictures */
    for(;;){
        uint64_t waited=time_us_64();
        while(!full){
            if(ended){printf("video ended\n"); status("THE END"); sleep_ms(2000); if(can_return)back_to_list(); back_to_os();}
            stream_poll(); keys();
            if(hinted&&!stalled&&time_us_64()-waited>700000){bar(shown_ms(),0xFFE0); status("BUFFERING"); stalled=1;}
        }
        uint64_t now=time_us_64(),at;
        if(now-waited>700000){stalls++; stall_us+=now-waited;} /* the picture waited for the network */
        if(!t0)t0=now-fdue*(uint64_t)frame_us;
        at=t0+fdue*(uint64_t)frame_us; /* keep the video's own timing */
        if(now>at+20000){late++; if(now>at+200000)t0+=now-at;} else while(time_us_64()<at)stream_poll();
        for(int x=0;x<OW;x++)xs[x]=x*fw/OW;
        /* window 320x180, centred, then raw pixels */
        uint8_t col[4]={0,16,(16+OW-1)>>8,(16+OW-1)&255},row[4]={0,39,0,39+OH-1},wr=0x2C;
        lcd_io_cmd(0x2A,col,4); lcd_io_cmd(0x2B,row,4);
        gpio_put(CS,0);gpio_put(DC,0);spi_write_blocking(spi0,&wr,1);gpio_put(DC,1);
        uint64_t a=time_us_64(); show(dma);
        dma_channel_wait_for_finish_blocking(dma); while(spi_is_busy(spi0)); gpio_put(CS,1);
        unsigned us=time_us_64()-a; total+=us; if(us>worst)worst=us;
        static uint64_t told; /* twice a second, unseen: which moment is on the screen, for the computer's sound */
        if(a-told>500000){told=a; printf("\033]7777;t;%u\007",(unsigned)(fdue*(uint64_t)frame_us/1000));}
        full=0; __sev();
        if(stalled||!hinted){stalled=0; status(""); if(hinted){bar(shown_ms(),0xFFFF); lastsec=~0u;}}
        clock_line();
        keys();
        if(++n==150){now=time_us_64(); printf("%u MHz  video time %u s  pictures/s %.1f  late %u  draw %u us (worst %u)  errors %u  waited %u times %u ms  reconnects %u\n",(unsigned)(clock_get_hz(clk_sys)/1000000),(unsigned)(fdue*(uint64_t)frame_us/1000000),150e6/(now-mark),late,total/150,worst,errs,stalls,(unsigned)(stall_us/1000),stream_reconnects); mark=now;n=late=worst=total=0;}
    }
}
