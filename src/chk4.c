#include <stdio.h>
#include <string.h>
#define __REC__ 1
#include "../inc/libmp4.h"
void DebugTrace(LPCTSTR f, ...) {(void)f;}
/* 复刻 CheckValid 排查 */
int main(void){
    FILE*f=fopen("/tmp/chk.mp4","rb");
    fseek(f,0,SEEK_END); long cb=ftell(f);
    printf("filesize=%ld\n", cb);
    fseek(f,0,SEEK_SET);
    long pos=0; int found=0;
    while(1){
        unsigned char b[8]; fseek(f,pos,SEEK_SET);
        if(fread(b,1,8,f)!=8) break;
        unsigned sz=(b[0]<<24)|(b[1]<<16)|(b[2]<<8)|b[3];
        printf("box %c%c%c%c sz=%u pos=%ld\n",b[4],b[5],b[6],b[7],sz,pos);
        if(sz<8) {printf("BAD sz<8\n");break;}
        if(pos+sz>cb){printf("BAD overflow\n");break;}
        if(!strncmp((char*)&b[4],"moov",4)) found=1;
        if(pos+sz==cb) break;
        pos+=sz;
    }
    printf("moov found=%d\n", found);
    return 0;
}
