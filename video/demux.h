/* MP4 (as YouTube sends it, pieces of moov/moof/mdat) -> plain H.264 with start codes, one pass, no seeking.
 * The includer gives: int get(void *,unsigned) (0 = stream ended) and int put(const void *,unsigned) (0 = full)
 * and void keep(void) (everything put so far is complete). */
static const unsigned char start4[4]={0,0,0,1};
static unsigned be32(const unsigned char *p){return (unsigned)p[0]<<24|p[1]<<16|p[2]<<8|p[3];}
static int skip(unsigned n){unsigned char t[512]; while(n){unsigned k=n<sizeof t?n:sizeof t; if(!get(t,k))return 0; n-=k;} return 1;}
static int put_sets(const unsigned char *p,const unsigned char *end){ /* p: the avcC box body */
    p+=5;
    for(int pass=0;pass<2;pass++){
        if(p>=end)return 0;
        int n=*p++&(pass?255:31);
        while(n--){ if(p+2>end)return 0; unsigned len=p[0]<<8|p[1]; p+=2; if(p+len>end||!put(start4,4)||!put(p,len))return 0; p+=len; }
    }
    keep(); return 1;
}
static void demux(void){
    unsigned char h[8],t[512];
    while(get(h,8)){
        unsigned size=be32(h); if(size<8)return; size-=8;
        if(!memcmp(h+4,"moov",4)){
            if(size>65536)return;
            unsigned char *m=malloc(size); if(!m||!get(m,size))return;
            for(unsigned i=4;i+4<size;i++) if(!memcmp(m+i,"avcC",4)){ if((m[i+8]&3)!=3||!put_sets(m+i+4,m+size))return; break; }
            free(m);
        }else if(!memcmp(h+4,"mdat",4)){
            while(size>=4){
                if(!get(t,4))return;
                unsigned n=be32(t); size-=4; if(n>size||!put(start4,4))return; size-=n;
                while(n){unsigned k=n<sizeof t?n:sizeof t; if(!get(t,k)||!put(t,k))return; n-=k;}
                keep();
            }
            if(!skip(size))return;
        }else if(!skip(size))return;
    }
}
