#include <stdio.h>
#define __REC__ 1
#include "../inc/libmp4.h"
void DebugTrace(LPCTSTR f, ...) {(void)f;}
int main(void){
    CMP4Write w;
    printf("open=%d\n", w.Open("/tmp/mini.mp4"));
    char *s64 = CMP4Base::base64Encode("HELLO", 5);
    printf("b64=%s\n", s64);
    delete[] s64;
    w.Close();
    printf("closed\n");
    return 0;
}
