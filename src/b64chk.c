#include <stdio.h>
#define __REC__ 1
#include "../inc/libmp4.h"
void DebugTrace(LPCTSTR f, ...) {(void)f;}
extern char* CMP4Base_base64Encode(char const*, unsigned);
int main(){
    static const unsigned char sps[] = {0x67,0x64,0x00,0x1f,0xac,0xd9,0x40,0x50,0x05,0xbb,0x01,0x6c};
    char* r = CMP4Base::base64Encode((const char*)sps, sizeof(sps));
    printf("sps64=%s\n", r);
    return 0;
}
