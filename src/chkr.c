#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#define __REC__ 1
#include "../inc/libmp4.h"
void DebugTrace(LPCTSTR f, ...) {(void)f;}
static const unsigned char sps[] = {0x67,0x64,0x00,0x1f,0xac,0xd9,0x40,0x50,0x05,0xbb,0x01,0x6c};
static const unsigned char pps[] = {0x68,0xeb,0xe3,0xcb,0x22,0xc0};
int main(void){
    const char *tmp = "/tmp/crash.tmp";
    {
        CMP4Write w;
        w.Open(tmp);
        char *s64 = CMP4Base::base64Encode((const char*)sps, sizeof(sps));
        char *p64 = CMP4Base::base64Encode((const char*)pps, sizeof(pps));
        char sprop[256]; snprintf(sprop,sizeof(sprop),"%s,%s",s64,p64);
        delete[] s64; delete[] p64;
        w.InitVideo(96, CSize(640,360), sprop);
        w.InitAudio(RTP_TYPE_ULAW);
        unsigned char v[64];
        unsigned char idr[]={0,0,0,1,0x65,0x88}; unsigned char pf[]={0,0,0,1,0x41,0x9a};
        memcpy(v,idr,sizeof(idr)); w.WriteFrame(1,v,sizeof(idr),0);
        memcpy(v,pf,sizeof(pf)); w.WriteFrame(1,v,sizeof(pf),3600);
        memcpy(v,pf,sizeof(pf)); w.WriteFrame(1,v,sizeof(pf),7200);
        unsigned char a[320]; memset(a,0xFF,sizeof(a));
        w.WriteFrameEx(0,a,320,0);
        w.WriteFrameEx(0,a,320,320);
        /* 不 Close, 模拟崩溃 */
    }
    /* dump 顶层 box */
    FILE*f=fopen(tmp,"rb"); fseek(f,0,SEEK_END); long cb=ftell(f);
    printf("filesize=%ld\n", cb);
    long pos=0;
    while(pos+8<=cb){
        unsigned char b[9]; fseek(f,pos,SEEK_SET);
        if(fread(b,1,8,f)!=8) break; b[8]=0;
        unsigned sz=(b[0]<<24)|(b[1]<<16)|(b[2]<<8)|b[3];
        printf("box '%.4s' sz=%u pos=%ld %s\n", b+4, sz, pos, sz<8?"(size<8!)":"");
        if(sz<8) break;
        pos+=sz;
    }
    fclose(f);
    /* Repair */
    CMP4Repair rep;
    printf("rep.open=%d\n", rep.Open(tmp));
    printf("status=%d (Fail=-1 Unknown=0 JCOK=1 JCOX=2 JCOR=3)\n", rep.GetMP4FileStatus());
    return 0;
}
