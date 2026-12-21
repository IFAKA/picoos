/* Mac check: cc demux_test.c -o /tmp/d && /tmp/d < video.mp4 > video.h264 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int get(void *d,unsigned n){return fread(d,1,n,stdin)==n;}
static int put(const void *s,unsigned n){return fwrite(s,1,n,stdout)==n;}
static void keep(void){}
#include "demux.h"
int main(void){demux();return 0;}
