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

static void writeFile(const char *path, const BYTE *data, size_t size)
{
    FILE *file = fopen(path, "wb");
    if (file != NULL) {
        if (size != 0)
            fwrite(data, 1, size, file);
        fclose(file);
    }
}

static void testPrimitives()
{
    static const char *plain[] = { "", "M", "Ma", "Man" };
    static const char *encoded[] = { "", "TQ==", "TWE=", "TWFu" };
    for (unsigned i = 0; i < sizeof(plain) / sizeof(plain[0]); ++i) {
        char *text = CMP4Base::base64Encode(plain[i], strlen(plain[i]));
        CHECK("base64 encode lengths", strcmp(text, encoded[i]) == 0);
        unsigned size = 0;
        BYTE *decoded = CMP4Base::base64Decode(text, size, FALSE);
        CHECK("base64 decode lengths", size == strlen(plain[i]) &&
              memcmp(decoded, plain[i], size) == 0);
        delete[] decoded;
        delete[] text;
    }

    BYTE bytes[2] = { 0xAA, 0x55 };
    CBitStream bits;
    CHECK("bitstream references caller buffer", bits.Init(bytes, 16, 0) == TRUE);
    CHECK("bitstream peek does not advance", bits.Peek(4) == 0xA && bits.GetBitPos() == 0);
    CHECK("bitstream external write", bits.WriteBit(0, 0x5, 4) == TRUE && bytes[0] == 0x5A);
    CHECK("bitstream skip", bits.SkipBit(8) == TRUE && bits.Read(8) == 0x55);
    CHECK("bitstream end init", bits.Init(bytes, 16, 16) == FALSE);
    CHECK("bitstream hex init", bits.Init("A55A") == TRUE && bits.Read(16) == 0xA55A);
    CHECK("bitstream odd hex rejected", bits.Init("ABC") == FALSE);

    BYTE m4i[] = { 0, 0, 1, 0xB6, 0x00 };
    BYTE m4p[] = { 0, 0, 1, 0xB6, 0x40 };
    BYTE m4b[] = { 0, 0, 1, 0xB6, 0x80 };
    CHECK("mpeg4 iframe classify", CMP4Base::GetMpeg4FrameType(m4i) == eMpeg4_IFrame);
    CHECK("mpeg4 pframe classify", CMP4Base::GetMpeg4FrameType(m4p) == eMpeg4_PFrame);
    CHECK("mpeg4 bframe classify", CMP4Base::GetMpeg4FrameType(m4b) == eMpeg4_BFrame);
    BYTE h264i[] = { 0, 0, 0, 1, 0x65, 0 };
    BYTE h264p[] = { 0, 0, 0, 1, 0x41, 0 };
    BYTE h265i[] = { 0, 0, 0, 1, (BYTE)(19 << 1), 1 };
    CHECK("h264 classify", CMP4Base::IsH264IFrame(h264i) && !CMP4Base::IsH264IFrame(h264p));
    CHECK("h265 classify", CMP4Base::IsH265IFrame(h265i));
}

static void testInvalidFiles()
{
    char path[128];
    snprintf(path, sizeof(path), "/tmp/test_edges_%d.mp4", (int)getpid());
    CMP4Read reader;
    CHECK("reader null path", reader.Open(NULL) == -1);
    CHECK("reader missing path", reader.Open("/tmp/libmp4_missing_file") == -1);

    writeFile(path, NULL, 0);
    CHECK("reader empty file", reader.Open(path) == -1);
    const BYTE shortAtom[] = { 0, 0, 0, 8, 'f', 't', 'y' };
    writeFile(path, shortAtom, sizeof(shortAtom));
    CHECK("reader truncated atom", reader.Open(path) == -1);
    const BYTE oversized[] = { 0, 0, 1, 0, 'm', 'o', 'o', 'v' };
    writeFile(path, oversized, sizeof(oversized));
    CHECK("reader oversized atom", reader.Open(path) == -1);
    const BYTE noMoov[] = { 0, 0, 0, 8, 'f', 't', 'y', 'p' };
    writeFile(path, noMoov, sizeof(noMoov));
    CHECK("reader missing moov", reader.Open(path) == -1);

    CMP4Repair repair;
    CHECK("repair missing path", repair.Open("/tmp/libmp4_missing_file") == -1);
    CHECK("repair unknown open", repair.Open(path) == 0);
    CHECK("repair unknown status", repair.GetMP4FileStatus() == eMP4File_Unknown);
    CHECK("repair unknown rejected", repair.Repair() == -1);
    repair.Close();
    unlink(path);
}

static void testApiBoundaries()
{
    char path[128];
    snprintf(path, sizeof(path), "/tmp/test_edges_valid_%d.mp4", (int)getpid());
    CMP4Write writer;
    BYTE frame[16] = { 0, 0, 1, 0xB6, 0x00 };
    CHECK("writer init before open", writer.InitVideo(96, CSize(320, 240), NULL) == -1);
    CHECK("writer write before open", writer.WriteFrame(TRUE, frame, sizeof(frame), 0) == -1);
    CHECK("writer null path", writer.Open(NULL) == -1);
    CHECK("writer open", writer.Open(path, MP4_FLAGS_AUTO_FFLUSH) == 0);
    CHECK("auto flush implies repair flag", (writer.GetMP4Flags() & MP4_FLAGS_JCOK) != 0);
    CHECK("writer duplicate open", writer.Open(path) == -1);
    CHECK("writer init video", writer.InitVideo(96, CSize(320, 240), NULL) == 0);
    CHECK("writer video without audio", writer.WriteFrame(TRUE, frame, sizeof(frame), 0) == 0);
    LONGLONG fileSize = 0;
    CHECK("writer file size", writer.GetFileSize(&fileSize) == TRUE && fileSize > 0);
    CHECK("writer flush", writer.fflush() == 0);
    CHECK("writer close", writer.Close() == 0);
    CHECK("writer repeated close", writer.Close() == 0);

    CMP4Read reader;
    CHECK("boundary reader open", reader.Open(path) == 0);
    tagMP4AudioInfo ai;
    CHECK("missing audio info", reader.GetAudioInfo(ai) == -1);
    CHECK("iframe negative index", reader.IsIFrame(-1) == FALSE);
    CHECK("iframe past end", reader.IsIFrame(1) == FALSE);
    CHECK("seek negative frame", reader.SeekToFrame(-1) == -1);
    CHECK("seek past end", reader.SeekToFrame(1) == -1);
    CHECK("prev iframe at start", reader.SeekToPrevIFrame() == -1);
    BYTE small[2];
    int read = 123;
    DWORD32 duration = 0;
    int required = reader.ReadVideoFrame(small, sizeof(small), read, duration);
    CHECK("video small buffer reports required size",
          required > (int)sizeof(small) && read == 0 && duration == 0);
    CHECK("audio read without track", reader.ReadAudioFrame(small, sizeof(small), read, duration) == -1);
    BYTE extra[16];
    int extraSize = 123;
    CHECK("missing h264 config", reader.GetExtData(eExtData_sps, extra, sizeof(extra), extraSize) == -1);
    int index = 0, count = 0;
    CHECK("video sample indices", reader.GetIndexSplNum(1, index, count) == 0 && count == 1);
    CHECK("invalid sample track", reader.GetIndexSplNum(2, index, count) == -1);
    reader.Close();
    unlink(path);
}

int main()
{
    testPrimitives();
    testInvalidFiles();
    testApiBoundaries();
    printf("\n%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
