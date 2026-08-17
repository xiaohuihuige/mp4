#include <stdio.h>
#include <string.h>
#define __REC__ 1
#include "../inc/libmp4.h"
void DebugTrace(LPCTSTR f, ...) {(void)f;}
static const unsigned char sps[] = {0x67,0x64,0x00,0x1f,0xac,0xd9,0x40,0x50,0x05,0xbb,0x01,0x6c};
static const unsigned char pps[] = {0x68,0xeb,0xe3,0xcb,0x22,0xc0};
int main(void){
    CMP4Write w;
    w.Open("/tmp/chk.mp4");
    char *s64 = CMP4Base::base64Encode((const char*)sps, sizeof(sps));
    char *p64 = CMP4Base::base64Encode((const char*)pps, sizeof(pps));
    char sprop[256]; snprintf(sprop,sizeof(sprop),"%s,%s",s64,p64);
    delete[] s64; delete[] p64;
    w.InitVideo(96, CSize(320,240), sprop);
    unsigned char v[64]; unsigned char idr[]={0,0,0,1,0x65,0x88}; unsigned char pf[]={0,0,0,1,0x41,0x9a};
    memcpy(v,idr,sizeof(idr)); w.WriteFrame(1,v,sizeof(idr),0);
    memcpy(v,pf,sizeof(pf)); w.WriteFrame(1,v,sizeof(pf),3600);
    w.Close();

    /* dump 顶层 box */
    FILE*f=fopen("/tmp/chk.mp4","rb");
    long pos=0;
    while(1){
        unsigned char b[8]; fseek(f,pos,SEEK_SET);
        if(fread(b,1,8,f)!=8) break;
        unsigned int sz=(b[0]<<24)|(b[1]<<16)|(b[2]<<8)|b[3];
        printf("box %c%c%c%c size=%u at %ld\n",b[4],b[5],b[6],b[7],sz,pos);
        if(sz<8) break;
        pos+=sz;
    }
    fclose(f);
    return 0;
}
