/* A JSON reader that keeps nothing: one byte in, events out (keys, characters of string values, digits, braces). The
 * includer says what to do with them. A string is a key unless a colon came just before it (so strings inside arrays
 * show up as keys: harmless, nobody asks for those). yj.depth counts open { and [ . yj.prev is the last byte before this one. */
#include <string.h>
static struct {unsigned char in_str,esc,u_left,is_key,after_colon,in_num,prev; unsigned uni,depth,klen; char key[16];} yj;
struct ytj_hooks {
    void (*key)(const char *k,unsigned len);      /* a key ended; k keeps the first 16 characters */
    void (*sbegin)(void);                         /* a string value starts */
    void (*schar)(unsigned c);                    /* a character of it, unescaped (\uXXXX gives the number) */
    void (*send)(void);
    void (*num)(unsigned char digit,int first);   /* a digit of a number value */
    void (*numend)(void);
    int (*punct)(unsigned char c);                /* { [ , ] } ; depth is already counted for the closing ones. 1 = stop */
};
static void ytj_reset(void){ memset(&yj,0,sizeof yj); }
static int ytj_byte(unsigned char c,const struct ytj_hooks *h){
    if(yj.in_str){
        if(yj.u_left){
            yj.uni=yj.uni<<4|(c<='9'?c-'0':(c|32)-'a'+10);
            if(!--yj.u_left&&!yj.is_key)h->schar(yj.uni);
            return 0;
        }
        if(yj.esc){
            yj.esc=0;
            if(c=='u'){yj.u_left=4; yj.uni=0; return 0;}
            if(c=='n')c='\n'; else if(c=='t')c='\t'; /* \" \\ \/ stand for themselves */
        }else if(c=='\\'){yj.esc=1; return 0;}
        else if(c=='"'){
            yj.in_str=0; yj.prev='"';
            if(yj.is_key)h->key(yj.key,yj.klen); else h->send();
            return 0;
        }
        if(yj.is_key){ if(yj.klen<sizeof yj.key)yj.key[yj.klen]=c; yj.klen++; } else h->schar(c);
        return 0;
    }
    if(yj.in_num&&(c<'0'||c>'9')){yj.in_num=0; h->numend();}
    if(c==' '||c=='\n'||c=='\r'||c=='\t')return 0;
    if(c==':'){yj.after_colon=1; return 0;}
    int stop=0;
    if(c=='"'){
        yj.in_str=1; yj.is_key=!yj.after_colon; yj.klen=0;
        if(!yj.is_key)h->sbegin();
    }else if(c>='0'&&c<='9'){
        h->num(c,!yj.in_num); yj.in_num=1;
    }else if(c=='{'||c=='['){
        stop=h->punct(c); yj.depth++;
    }else if(c=='}'||c==']'){
        if(yj.depth)yj.depth--;
        stop=h->punct(c);
    }else if(c==',')stop=h->punct(c);
    yj.after_colon=0; yj.prev=c;
    return stop;
}
