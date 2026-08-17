/*
 * test_mp4.cpp — 重建版 libmp4 回归测试
 * 覆盖: 写入(H264+ulaw) -> 读取往返、GetExtData、Seek、断电修复(JCOX->Repair)
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

#define __REC__ 1
#include "../inc/libmp4.h"

void DebugTrace(LPCTSTR lpszFormat, ...)
{
    /* 静默 ASSERT 输出 */
    (void)lpszFormat;
}

static int fail_cnt = 0;
#define CHECK(desc, cond) do { \
    if (cond) printf("  [OK]   %s\n", desc); \
    else { printf("  [FAIL] %s\n", desc); fail_cnt++; } \
} while (0)

/* 模拟 SPS/PPS(base64 与固件 record_save_session 相同流程) */
static const unsigned char sps[] = {
    0x67, 0x64, 0x00, 0x1f, 0xac, 0xd9, 0x40, 0x50, 0x05, 0xbb, 0x01, 0x6c
};
static const unsigned char pps[] = { 0x68, 0xeb, 0xe3, 0xcb, 0x22, 0xc0 };

int main(void)
{
    char path[256];
    snprintf(path, sizeof(path), "/tmp/test_mp4_%d.mp4", (int)getpid());

    /* ---------- 写入 ---------- */
    printf("== write h264+ulaw ==\n");
    {
        CMP4Write w;
        CHECK("open", w.Open(path) == 0);

        char *sps64 = CMP4Base::base64Encode((const char *)sps, sizeof(sps));
        char *pps64 = CMP4Base::base64Encode((const char *)pps, sizeof(pps));
        char sprop[256];
        snprintf(sprop, sizeof(sprop), "%s,%s", sps64, pps64);
        delete[] sps64;
        delete[] pps64;

        CHECK("initvideo", w.InitVideo(96, CSize(1920, 1080), sprop) == 0);
        CHECK("initaudio", w.InitAudio(RTP_TYPE_ULAW) == 0);

        /* I 帧(带 AnnexB 起始码) + 4 个 P 帧 */
        unsigned char vbuf[512];
        int i;
        unsigned char idr[] = { 0,0,0,1, 0x65, 0x88, 0x84, 0x21, 0xa0 };
        unsigned char pf[]  = { 0,0,0,1, 0x41, 0x9a, 0x20, 0x1f };
        memcpy(vbuf, idr, sizeof(idr));
        CHECK("write I", w.WriteFrame(1, vbuf, sizeof(idr), 0) == 0);
        for (i = 1; i <= 4; i++) {
            memcpy(vbuf, pf, sizeof(pf));
            CHECK("write P", w.WriteFrame(1, vbuf, sizeof(pf), i * 3600) == 0);
        }

        /* ulaw 音频帧(WriteFrameEx 裸数据) */
        unsigned char abuf[320];
        memset(abuf, 0xFF, sizeof(abuf));
        for (i = 0; i < 5; i++)
            CHECK("write audio", w.WriteFrameEx(0, abuf, 320, i * 320) == 0);

        CHECK("close", w.Close() == 0);
    }

    /* ---------- 读取 ---------- */
    printf("== read back ==\n");
    {
        CMP4Read r;
        CHECK("open", r.Open(path) == 0);

        tagMP4VideoInfo vi;
        CHECK("getvideoinfo", r.GetVideoInfo(vi) == 0);
        printf("     video: %dx%d type=%d frames=%u ts=%u dur=%u fps=%.2f\n",
               vi.width, vi.height, vi.video_type, vi.frame_count,
               vi.timescale, vi.duration, vi.fps);
        CHECK("video type h264", vi.video_type == eVideoType_H264);
        CHECK("frame count 5", vi.frame_count == 5);
        CHECK("video size", vi.width == 1920 && vi.height == 1080);

        tagMP4AudioInfo ai;
        CHECK("getaudioinfo", r.GetAudioInfo(ai) == 0);
        CHECK("audio frames 5", ai.frame_count == 5);

        /* GetExtData */
        unsigned char buf[512];
        int cb;
        CHECK("ext sps", r.GetExtData(eExtData_sps, buf, sizeof(buf), cb) == 0
              && (unsigned)cb == sizeof(sps)
              && memcmp(buf, sps, cb) == 0);
        CHECK("ext pps", r.GetExtData(eExtData_pps, buf, sizeof(buf), cb) == 0
              && (unsigned)cb == sizeof(pps)
              && memcmp(buf, pps, cb) == 0);

        /* 逐帧读取 */
        unsigned char fbuf[600 * 1024];
        int cbRead;
        DWORD32 dur;
        int nIFrame = 0, nFrames = 0, ret;
        while ((ret = r.ReadVideoFrame(fbuf, sizeof(fbuf), cbRead, dur)) == 0) {
            if (r.IsIFrame(r.GetCurVideoFrame()))
                nIFrame++;
            nFrames++;
        }
        CHECK("read 5 frames", nFrames == 5);
        CHECK("1 I frame", nIFrame == 1);

        /* 音频帧 */
        int nAudio = 0;
        while (r.ReadAudioFrame(fbuf, sizeof(fbuf), cbRead, dur) == 0)
            nAudio++;
        CHECK("read 5 audio", nAudio == 5);

        /* Seek 到第 2 帧再读: GetCurFrame 返回"已读"帧索引, 读前 = 1 */
        CHECK("seektoframe", r.SeekToFrame(2) == 0);
        CHECK("cur frame 1", r.GetCurVideoFrame() == 1);
        ret = r.ReadVideoFrame(fbuf, sizeof(fbuf), cbRead, dur);
        CHECK("read after seek", ret == 0 && cbRead > 0);

        /* 从头开始: 读到第 0 帧后 SeekToIFrame 停在 I 帧上 */
        CHECK("seek to 0", r.SeekToFrame(0) == 0);
        ret = r.ReadVideoFrame(fbuf, sizeof(fbuf), cbRead, dur);
        CHECK("read frame 0", ret == 0);
        CHECK("seektoiframe", r.SeekToIFrame() == 0);
        ret = r.ReadVideoFrame(fbuf, sizeof(fbuf), cbRead, dur);
        CHECK("first frame is I", ret == 0 && r.IsIFrame(r.GetCurVideoFrame()));

        /* SeekToPrevIFrame: 从 P 帧回到上一个 I 帧 */
        r.SeekToFrame(3);
        r.ReadVideoFrame(fbuf, sizeof(fbuf), cbRead, dur);
        CHECK("seektopreviframe", r.SeekToPrevIFrame() == 0);
        ret = r.ReadVideoFrame(fbuf, sizeof(fbuf), cbRead, dur);
        CHECK("prev is I", ret == 0 && r.IsIFrame(r.GetCurVideoFrame()));

        r.Close();
    }

    /* ---------- 断电修复模拟 ---------- */
    printf("== crash repair ==\n");
    {
        /* 再写一个文件, 写一半模拟断电(不 Close, 直接 abandon) */
        char tmp[256];
        snprintf(tmp, sizeof(tmp), "/tmp/test_mp4_%d.tmp", (int)getpid());
        {
            CMP4Write w;
            w.Open(tmp);
            char *sps64 = CMP4Base::base64Encode((const char *)sps, sizeof(sps));
            char *pps64 = CMP4Base::base64Encode((const char *)pps, sizeof(pps));
            char sprop[256];
            snprintf(sprop, sizeof(sprop), "%s,%s", sps64, pps64);
            delete[] sps64; delete[] pps64;
            w.InitVideo(96, CSize(640, 360), sprop);
            w.InitAudio(RTP_TYPE_ULAW);

            unsigned char vbuf[256];
            unsigned char idr[] = { 0,0,0,1, 0x65, 0x88, 0x84, 0x21, 0xa0 };
            unsigned char pf[]  = { 0,0,0,1, 0x41, 0x9a, 0x20, 0x1f };
            int i;
            memcpy(vbuf, idr, sizeof(idr));
            w.WriteFrame(1, vbuf, sizeof(idr), 0);
            for (i = 1; i <= 3; i++) {
                memcpy(vbuf, pf, sizeof(pf));
                w.WriteFrame(1, vbuf, sizeof(pf), i * 3600);
            }
            unsigned char abuf[320];
            memset(abuf, 0xFF, sizeof(abuf));
            for (i = 0; i < 3; i++)
                w.WriteFrameEx(0, abuf, 320, i * 320);
            /* 不 Close — 模拟崩溃(JCOX 状态留在文件里) */
        }

        CMP4Repair rep;
        CHECK("repair open", rep.Open(tmp) == 0);
        eMP4FileStatus fs = rep.GetMP4FileStatus();
        printf("     status=%d (JCOX=%d)\n", fs, eMP4File_JCOX);
        CHECK("status JCOX", fs == eMP4File_JCOX);
        CHECK("repair ok", rep.Repair() == 0);
        rep.Close();

        CHECK("repaired status open", rep.Open(tmp) == 0);
        CHECK("status JCOR", rep.GetMP4FileStatus() == eMP4File_JCOR);
        CHECK("reject repeated repair", rep.Repair() == -1);
        rep.Close();

        CMP4Read r;
        int repairedOpen = r.Open(tmp);
        CHECK("open repaired", repairedOpen == 0);
        tagMP4VideoInfo vi;
        int videoInfoResult = repairedOpen == 0 ? r.GetVideoInfo(vi) : -1;
        printf("     repaired: frames=%u\n", vi.frame_count);
        CHECK("repaired frames 4", videoInfoResult == 0 && vi.frame_count == 4);

        unsigned char fbuf[600 * 1024];
        int cbRead, nFrames = 0;
        DWORD32 dur;
        if (videoInfoResult == 0) {
            while (r.ReadVideoFrame(fbuf, sizeof(fbuf), cbRead, dur) == 0)
                nFrames++;
        }
        CHECK("read 4 frames repaired", nFrames == 4);
        r.Close();

        unlink(tmp);
    }

    {
        CMP4Repair rep;
        CHECK("closed status open", rep.Open(path) == 0);
        CHECK("status JCOK", rep.GetMP4FileStatus() == eMP4File_JCOK);
        CHECK("reject closed repair", rep.Repair() == -1);
    }

    unlink(path);
    printf("\n%s: %d failure(s)\n", fail_cnt ? "FAILED" : "PASSED", fail_cnt);
    return fail_cnt ? 1 : 0;
}
