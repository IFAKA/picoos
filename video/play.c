/* Pico only: core 1 decodes H.264 from flash, core 0 turns it into colour pixels and feeds the screen by DMA. */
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
#include "hardware/watchdog.h"
#define clip (IN_FLASH(VIDEO_AT)+4096)
static size_t clip_len;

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
static void *al(void *c,WORD32 a,WORD32 n){void *p=memalign(16,n); if(!p)printf("out of memory at %d\n",(int)n); return p;}
static void fr(void *c,void *p){free(p);}
static volatile unsigned dec_us,dec_n,errs;
static size_t next_nal(size_t i){
    for(i+=3;i+3<clip_len;i++) if(!clip[i]&&!clip[i+1]&&(clip[i+2]==1||(!clip[i+2]&&clip[i+3]==1)))return i;
    return clip_len;
}
static int nal_head(size_t i){while(!clip[i])i++; return clip[i+1];}
static void decode(void){
    ih264d_create_ip_t ci={0}; ih264d_create_op_t co={0};
    ci.s_ivd_create_ip_t.u4_size=sizeof ci; ci.s_ivd_create_ip_t.e_cmd=IVD_CMD_CREATE;
    ci.s_ivd_create_ip_t.e_output_format=IV_YUV_420P; ci.s_ivd_create_ip_t.pf_aligned_alloc=al; ci.s_ivd_create_ip_t.pf_aligned_free=fr;
    co.s_ivd_create_op_t.u4_size=sizeof co;
    if(ih264d_api_function(0,&ci,&co)){printf("create fail\n");for(;;)__wfe();}
    iv_obj_t *h=co.s_ivd_create_op_t.pv_handle; h->pv_fxns=(void*)ih264d_api_function; h->u4_size=sizeof(iv_obj_t);
    ih264d_ctl_set_num_cores_ip_t ni={sizeof ni,IVD_CMD_VIDEO_CTL,(IVD_CONTROL_API_COMMAND_TYPE_T)IH264D_CMD_CTL_SET_NUM_CORES,1}; ih264d_ctl_set_num_cores_op_t no={sizeof no}; ih264d_api_function(h,&ni,&no);
    ivd_ctl_set_config_ip_t si={0}; ivd_ctl_set_config_op_t so={0}; si.u4_size=sizeof si; so.u4_size=sizeof so;
    si.e_cmd=IVD_CMD_VIDEO_CTL; si.e_sub_cmd=IVD_CMD_CTL_SETPARAMS; si.e_vid_dec_mode=IVD_DECODE_FRAME; si.e_frm_skip_mode=IVD_SKIP_NONE; si.e_frm_out_mode=IVD_DECODE_FRAME_OUT;
    ih264d_api_function(h,&si,&so);
    static unsigned char dummy[4];
    for(unsigned base=0;;){ /* base: frame slots used by earlier loops of the clip */
        unsigned seen=0;
        for(size_t off=0,end;off<clip_len;off=end){
            end=next_nal(off);
            int hd=nal_head(off),type=hd&31;
            if(type==1||type==5){
                if(type==1&&!(hd&0x60)){seen++;continue;} /* B picture: nothing is built from it, so leave it out */
                unsigned after=0; /* B pictures stored after this one are shown before it */
                for(size_t p=end;p<clip_len;p=next_nal(p)){int h2=nal_head(p),t=h2&31; if(t==1&&!(h2&0x60))after++; else if(t==1||t==5)break;}
                due=base+seen+after; seen++;
            }
            ivd_video_decode_ip_t di={0}; ivd_video_decode_op_t dp={0};
            di.u4_size=sizeof di; dp.u4_size=sizeof dp; di.e_cmd=IVD_CMD_VIDEO_DECODE; di.pv_stream_buffer=(void*)(clip+off); di.u4_num_Bytes=end-off;
            di.s_out_buffer.u4_num_bufs=3;
            for(int i=0;i<3;i++){di.s_out_buffer.pu1_bufs[i]=dummy; di.s_out_buffer.u4_min_out_buf_size[i]=i?18432:73728;}
            if(ih264d_api_function(h,&di,&dp))errs++;
        }
        base+=seen;
    }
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
static uint32_t stack1[1536];
void lcd_bar(int done,int total,int colour){ /* progress along the bottom; colour 0 = clear the screen */
    int w=colour?(int)((long long)done*320/total):320,y=colour?220:0,h=colour?8:240;
    if(!w)return;
    uint8_t col[4]={0,0,(w-1)>>8,(w-1)&255},row[4]={0,y,0,y+h-1},wr=0x2C,px[2]={colour>>8,colour};
    lcd_io_cmd(0x2A,col,4); lcd_io_cmd(0x2B,row,4);
    gpio_put(CS,0);gpio_put(DC,0);spi_write_blocking(spi0,&wr,1);gpio_put(DC,1);
    for(int i=0;i<w*h;i++)spi_write_blocking(spi0,px,2);
    gpio_put(CS,1);
}
void back_to_os(void){
    watchdog_hw->scratch[0]=0; watchdog_reboot(0,0,100); for(;;)tight_loop_contents();
}
void check_quit(void){if(getchar_timeout_us(0)=='q')back_to_os();}
int main(void){
    clock_configure(clk_peri,0,CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLK_SYS,clock_get_hz(clk_sys),clock_get_hz(clk_sys));
    stdio_init_all();
    spi_init(spi0,62500000); spi_set_format(spi0,8,SPI_CPOL_0,SPI_CPHA_0,SPI_MSB_FIRST);
    gpio_set_function(SCK,GPIO_FUNC_SPI); gpio_set_function(MOSI,GPIO_FUNC_SPI);
    const int pins[]={CS,DC,RST,BL}; for(int i=0;i<4;i++){gpio_init(pins[i]);gpio_put(pins[i],i<3);gpio_set_dir(pins[i],GPIO_OUT);}
    lcd_init(); lcd_bar(0,1,0); gpio_put(BL,1);
    sleep_ms(2500); /* let the Mac open USB first */
    if(!memcmp(IN_FLASH(URL_AT),"URL1",4))download();
    if(memcmp(IN_FLASH(VIDEO_AT),"VID1",4)){printf("yt: no video saved\n"); sleep_ms(2000); back_to_os();}
    uint32_t len; memcpy(&len,IN_FLASH(VIDEO_AT)+4,4); clip_len=len;
    int dma=dma_claim_unused_channel(true); dma_channel_config c=dma_channel_get_default_config(dma);
    channel_config_set_transfer_data_size(&c,DMA_SIZE_8); channel_config_set_dreq(&c,spi_get_dreq(spi0,true));
    dma_channel_configure(dma,&c,&spi_get_hw(spi0)->dr,0,0,false);
    for(int i=0;i<256;i++){ty[i]=(i-16)*75+32; tv_r[i]=(i-128)*102; tv_g[i]=(i-128)*-52; tu_g[i]=(i-128)*-25; tu_b[i]=(i-128)*129;}
    extern char __StackLimit,end; printf("free for decoder: %u KB\n",(unsigned)(&__StackLimit-&end)/1024);
    multicore_launch_core1_with_stack(decode,stack1,sizeof stack1);
    uint64_t t0=0,mark=time_us_64(); unsigned n=0,late=0,worst=0,total=0; /* report every 150 pictures */
    for(;;){
        while(!full)__wfe();
        uint64_t now=time_us_64(),at;
        if(!t0)t0=now-fdue*33333ull;
        at=t0+fdue*33333ull; /* keep the video's own timing */
        if(now>at+20000){late++; if(now>at+200000)t0+=now-at;} else sleep_until(from_us_since_boot(at));
        for(int x=0;x<OW;x++)xs[x]=x*fw/OW;
        /* window 320x180, centred, then raw pixels */
        uint8_t col[4]={0,16,(16+OW-1)>>8,(16+OW-1)&255},row[4]={0,39,0,39+OH-1},wr=0x2C;
        lcd_io_cmd(0x2A,col,4); lcd_io_cmd(0x2B,row,4);
        gpio_put(CS,0);gpio_put(DC,0);spi_write_blocking(spi0,&wr,1);gpio_put(DC,1);
        uint64_t a=time_us_64(); show(dma);
        dma_channel_wait_for_finish_blocking(dma); while(spi_is_busy(spi0)); gpio_put(CS,1);
        unsigned us=time_us_64()-a; total+=us; if(us>worst)worst=us;
        full=0; __sev();
        check_quit();
        if(++n==150){now=time_us_64(); printf("%u MHz  video time %u s  pictures/s %.1f  late %u  draw %u us (worst %u)  errors %u\n",(unsigned)(clock_get_hz(clk_sys)/1000000),fdue/30,150e6/(now-mark),late,total/150,worst,errs); mark=now;n=late=worst=total=0;}
    }
}
