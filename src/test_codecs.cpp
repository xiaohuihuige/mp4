#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define __REC__ 1
#include "../inc/libmp4.h"

void DebugTrace(LPCTSTR, ...) {}

static int failures;
#define CHECK(name, condition) do { \
    if (condition) printf("  [OK]   %s\n", name); \
    else { printf("  [FAIL] %s\n", name); failures++; } \
} while (0)

static void checkMpeg4VolSize(const char *path, UINT width, UINT height)
{
    FILE *file = fopen(path, "rb");
    CHECK("mpeg4 vol open", file != NULL);
    if (file == NULL)
        return;

    BYTE data[4096];
    size_t size = fread(data, 1, sizeof(data), file);
    fclose(file);
    const BYTE prefix[] = {
        0x00, 0x00, 0x01, 0xB0, 0xF3, 0x00,
        0x00, 0x01, 0xB5, 0x0E, 0xE0, 0x40, 0xC0, 0xCF
    };
    BYTE *vol = NULL;
    for (size_t i = 0; i + 32 <= size; ++i) {
        if (memcmp(data + i, prefix, sizeof(prefix)) == 0) {
            vol = data + i;
            break;
        }
    }
    CHECK("mpeg4 vol present", vol != NULL);
    if (vol == NULL)
        return;

    CBitStream stream;
    stream.Init(vol, 32 * 8, 0);
    stream.SkipBit(0xD5);
    UINT actualWidth = stream.Read(13);
    stream.SkipBit(1);
    UINT actualHeight = stream.Read(13);
    CHECK("mpeg4 vol dimensions", actualWidth == width && actualHeight == height);
}

static void testBase64()
{
    char *encoded = CMP4Base::base64Encode("HELLO", 5);
    unsigned size = 0;
    unsigned char *decoded = CMP4Base::base64Decode(encoded, size, FALSE);
    CHECK("base64 padding", strcmp(encoded, "SEVMTE8=") == 0);
    CHECK("base64 round trip", size == 5 && memcmp(decoded, "HELLO", 5) == 0);
    delete[] decoded;
    delete[] encoded;

    BYTE bits[2] = { 0, 0 };
    CBitStream stream;
    CHECK("bitstream init", stream.Init(bits, 16, 0) == TRUE);
    CHECK("bitstream write offset", stream.WriteBit(3, 5, 3) == TRUE);
    CHECK("bitstream read offset", stream.Peek(6) == 5);
}

static void testMpeg4Amr()
{
    char path[128];
    snprintf(path, sizeof(path), "/tmp/test_codecs_m4_%d.mp4", (int)getpid());
    CMP4Write writer;
    CHECK("mpeg4 open", writer.Open(path) == 0);
    CHECK("mpeg4 init", writer.InitVideo(96, CSize(352, 288), NULL) == 0);
    CHECK("amr init", writer.InitAudio(RTP_TYPE_AMR) == 0);

    BYTE iframe[] = { 0, 0, 1, 0xB0, 0xF3, 0, 0, 1, 0xB6, 0x00 };
    BYTE pframe[] = { 0, 0, 1, 0xB6, 0x40 };
    CHECK("mpeg4 iframe", writer.WriteFrame(TRUE, iframe, sizeof(iframe), 0) == 0);
    CHECK("mpeg4 pframe", writer.WriteFrame(TRUE, pframe, sizeof(pframe), 3600) == 0);

    BYTE amr[27];
    amr[0] = 0xF0;
    amr[1] = 0x84;
    amr[2] = 0x04;
    memset(amr + 3, 0x55, 24);
    CHECK("amr aggregate", writer.WriteFrame(FALSE, amr, sizeof(amr), 0) == 0);
    CHECK("mpeg4/amr close", writer.Close() == 0);
    checkMpeg4VolSize(path, 352, 288);

    CMP4Read reader;
    CHECK("mpeg4/amr reopen", reader.Open(path) == 0);
    tagMP4VideoInfo vi;
    tagMP4AudioInfo ai;
    CHECK("mpeg4 info", reader.GetVideoInfo(vi) == 0 &&
          vi.video_type == eVideoType_Mpeg4 && vi.width == 352 && vi.height == 288);
    CHECK("amr info", reader.GetAudioInfo(ai) == 0 &&
          ai.type == RTP_TYPE_AMR && ai.frame_count == 2);
    BYTE frame[256];
    int cbRead = 0;
    DWORD32 duration = 0;
    CHECK("amr read 1", reader.ReadAudioFrame(frame, sizeof(frame), cbRead, duration) == 0 && cbRead == 13);
    CHECK("amr read 2", reader.ReadAudioFrame(frame, sizeof(frame), cbRead, duration) == 0 && cbRead == 13);
    reader.Close();
    unlink(path);
}

static void testH265()
{
    static const BYTE vps[] = { 0x40, 0x01, 0x0c, 0x01 };
    static const BYTE sps[] = { 0x42, 0x01, 0x01, 0x60, 0x00 };
    static const BYTE pps[] = { 0x44, 0x01, 0xc0 };
    char *vps64 = CMP4Base::base64Encode((const char *)vps, sizeof(vps));
    char *sps64 = CMP4Base::base64Encode((const char *)sps, sizeof(sps));
    char *pps64 = CMP4Base::base64Encode((const char *)pps, sizeof(pps));
    char sprop[256];
    snprintf(sprop, sizeof(sprop), "%s,%s,%s;HEVC", vps64, sps64, pps64);
    delete[] vps64;
    delete[] sps64;
    delete[] pps64;

    char path[128];
    snprintf(path, sizeof(path), "/tmp/test_codecs_h5_%d.mp4", (int)getpid());
    CMP4Write writer;
    CHECK("h265 open", writer.Open(path) == 0);
    CHECK("h265 init", writer.InitVideo(96, CSize(1280, 720), sprop) == 0);
    BYTE idr[] = { 0, 0, 0, 1, (BYTE)(19 << 1), 1, 0xaa };
    CHECK("h265 write", writer.WriteFrame(TRUE, idr, sizeof(idr), 0) == 0);
    CHECK("h265 close", writer.Close() == 0);

    CMP4Read reader;
    CHECK("h265 reopen", reader.Open(path) == 0);
    tagMP4VideoInfo vi;
    CHECK("h265 info", reader.GetVideoInfo(vi) == 0 && vi.video_type == eVideoType_H265);
    BYTE extra[64];
    int cb = 0;
    CHECK("h265 vps", reader.GetExtData(eExtData_vps, extra, sizeof(extra), cb) == 0 &&
          cb == (int)sizeof(vps) && memcmp(extra, vps, cb) == 0);
    CHECK("h265 sps", reader.GetExtData(eExtData_sps, extra, sizeof(extra), cb) == 0 &&
          cb == (int)sizeof(sps) && memcmp(extra, sps, cb) == 0);
    CHECK("h265 pps", reader.GetExtData(eExtData_pps, extra, sizeof(extra), cb) == 0 &&
          cb == (int)sizeof(pps) && memcmp(extra, pps, cb) == 0);
    reader.Close();
    unlink(path);
}

static void testMjpgAlaw()
{
    char path[128];
    snprintf(path, sizeof(path), "/tmp/test_codecs_mj_%d.mp4", (int)getpid());
    CMP4Write writer;
    CHECK("mjpg open", writer.Open(path) == 0);
    CHECK("mjpg init", writer.InitVideo(RTP_TYPE_MJPG, CSize(640, 480), NULL) == 0);
    CHECK("alaw init", writer.InitAudio(RTP_TYPE_ALAW) == 0);
    BYTE jpeg[] = { 0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 0xff, 0xd9 };
    BYTE audio[160];
    memset(audio, 0xd5, sizeof(audio));
    CHECK("mjpg write", writer.WriteFrame(TRUE, jpeg, sizeof(jpeg), 0) == 0);
    CHECK("alaw write", writer.WriteFrameEx(FALSE, audio, sizeof(audio), 0) == 0);
    CHECK("mjpg/alaw close", writer.Close() == 0);

    CMP4Read reader;
    CHECK("mjpg/alaw reopen", reader.Open(path) == 0);
    tagMP4VideoInfo vi;
    tagMP4AudioInfo ai;
    CHECK("mjpg info", reader.GetVideoInfo(vi) == 0 && vi.video_type == eVideoType_Mjpg &&
          vi.width == 640 && vi.height == 480 && reader.IsIFrame(0));
    CHECK("alaw info", reader.GetAudioInfo(ai) == 0 && ai.type == RTP_TYPE_ALAW && ai.frame_count == 1);
    reader.Close();
    unlink(path);
}

int main()
{
    testBase64();
    testMpeg4Amr();
    testH265();
    testMjpgAlaw();
    printf("\n%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
