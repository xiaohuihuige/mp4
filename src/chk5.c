#include <stdio.h>
#define __REC__ 1
#include "../inc/libmp4.h"
void DebugTrace(LPCTSTR f, ...) {(void)f;}
int main(void){
    CMP4Read r;
    printf("open=%d\n", r.Open("/tmp/t5.mp4"));
    unsigned char b[512]; int cb;
    int ret = r.GetExtData(eExtData_sps, b, sizeof(b), cb);
    printf("ext sps ret=%d cb=%d\n", ret, cb);
    if(ret==0){ for(int i=0;i<cb;i++) printf("%02x", b[i]); printf("\n"); }
    return 0;
}
