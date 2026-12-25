#!/usr/bin/env python3
# (v01.57) The display driver's scale_frame() against the same mix in floating point, at 13 sizes, with the sanitizers:
#     python3 tests/scale-frame.py <Wine tree>/dlls/wineps4.drv/vulkan.c
import os, subprocess, sys, tempfile

source = open(sys.argv[1]).read()
code = source[source.index('struct scale_step { int at'):source.index('static RECT scaled_place')]
head, tail = r"""#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <math.h>
#include <tmmintrin.h>
typedef int BOOL; typedef struct { int left, top, right, bottom; } RECT;
#define TRUE 1
#define FALSE 0
#define min(a,b) ((a)<(b)?(a):(b))
#define max(a,b) ((a)>(b)?(a):(b))
""", r"""static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec*1e3+t.tv_nsec/1e6;}
int main(void){
 int sizes[][2]={{640,480},{800,600},{1,1},{1,7},{7,1},{2,2},{3,5},{1280,720},{1280,1024},{1680,1050},{1919,1079},{1920,1080},{333,777}}, bad=0;
 for(unsigned n=0;n<sizeof(sizes)/sizeof(*sizes);n++) for(int swap=0;swap<2;swap++) for (int odd=0;odd<2;odd++){
  int w=sizes[n][0],h=sizes[n][1],W=1920,H=1080; int dw=max(1,min(W,H*w/h)-odd),dh=max(1,min(H,W*h/w)-odd);
  RECT p={(W-dw)/2,(H-dh)/2,(W-dw)/2+dw,(H-dh)/2+dh};
  uint32_t *src=malloc((size_t)w*h*4),*dst=malloc((size_t)W*H*4);
  for(int i=0;i<w*h;i++) src[i]=rand()*7u;
  double t=now(); scale_frame(dst,W,H,&p,(char*)src,w*4,w,h,swap); t=now()-t; int worst=0;
  for(int y=0;y<H;y+=(y<4||y>H-8)?1:7) for(int x=0;x<W;x++){
   uint8_t *d=(uint8_t*)&dst[y*W+x]; if(d[3]!=255) {bad++;continue;}
   if(x<p.left||x>=p.right||y<p.top||y>=p.bottom){ if(dst[y*W+x]!=0xff000000u) bad++; continue;}
   double sx=(x-p.left+.5)*w/dw-.5, sy=(y-p.top+.5)*h/dh-.5; sx=fmin(fmax(sx,0),w-1); sy=fmin(fmax(sy,0),h-1);
   int x0=sx,y0=sy,x1=min(x0+1,w-1),y1=min(y0+1,h-1); double fx=sx-x0,fy=sy-y0;
   for(int c=0;c<3;c++){int sc=swap?2-c:c;
    #define P(X,Y) (((uint8_t*)&src[(Y)*w+(X)])[sc])
    double v=(P(x0,y0)*(1-fx)+P(x1,y0)*fx)*(1-fy)+(P(x0,y1)*(1-fx)+P(x1,y1)*fx)*fy; int e=abs((int)lround(v)-d[c]); if(e>worst)worst=e;}}
  printf("%dx%d -> %dx%d swap %d: worst %d of 255, %.2f ms\n",w,h,dw,dh,swap,worst,t); if(worst>10) bad++;
  if (w==dw&&h==dh) for(int i=0;i<w*h;i++) if(!swap&&(src[i]|0xff000000u)!=dst[i]){bad++;break;}
  free(src);free(dst);}
 printf("%s (%d)\n",bad?"FAILED":"ok",bad);return !!bad;}
"""
with tempfile.TemporaryDirectory() as d:
    open(d + '/t.c', 'w').write(head + code + tail)
    subprocess.check_call(['gcc', '-g', '-O1', '-mssse3', '-fsanitize=address,undefined', '-o', d + '/t', d + '/t.c', '-lm'])
    sys.exit(subprocess.call([d + '/t']))
