#include <stdio.h>
#define __REC__ 1
#include "../inc/libmp4.h"
void DebugTrace(LPCTSTR f, ...) {(void)f;}
int main(void){
    CMP4Read r;
    printf("open=%d\n", r.Open("/tmp/chk.mp4"));
    return 0;
}
