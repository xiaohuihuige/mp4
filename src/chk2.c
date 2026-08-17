#include <stdio.h>
#include <string.h>
#define __REC__ 1
#include "../inc/libmp4.h"
void DebugTrace(LPCTSTR f, ...) {(void)f;}
int main(void){
    CMP4Read r;
    printf("open=%d\n", r.Open("/tmp/chk.mp4"));
    tagMP4VideoInfo vi;
    r.GetVideoInfo(vi);
    printf("vi: %dx%d type=%d frames=%u\n", vi.width, vi.height, vi.video_type, vi.frame_count);
    unsigned char buf[65536]; int cb; unsigned dur;
    printf("read1=%d\n", r.ReadVideoFrame(buf, sizeof(buf), cb, dur));
    printf("cb=%d\n", cb);
    return 0;
}
