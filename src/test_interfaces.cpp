#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <vector>

#define __REC__ 1
#include "../inc/libmp4.h"

void DebugTrace(LPCTSTR, ...) {}

static int failures;
#define CHECK(name, condition) do { \
    if (condition) printf("  [OK]   %s\n", name); \
    else { printf("  [FAIL] %s\n", name); failures++; } \
} while (0)

class MemoryReadFile : public IReadFile {
public:
    MemoryReadFile(const char *path) : pos(0), open(FALSE)
    {
        FILE *file = fopen(path, "rb");
        if (file == NULL)
            return;
        ::fseek(file, 0, SEEK_END);
        long size = ::ftell(file);
        ::fseek(file, 0, SEEK_SET);
        if (size > 0) {
            bytes.resize(size);
            open = ::fread(&bytes[0], 1, bytes.size(), file) == bytes.size();
        }
        fclose(file);
    }

    int fseek(long offset, int origin)
    {
        long next = origin == SEEK_SET ? offset :
                    origin == SEEK_CUR ? pos + offset : (long)bytes.size() + offset;
        if (next < 0 || next > (long)bytes.size())
            return -1;
        pos = next;
        return 0;
    }

    long GetFileSize() { return bytes.size(); }
    long ftell() { return pos; }
    size_t fread(void *buffer, size_t size, size_t count)
    {
        size_t requested = size * count;
        size_t available = bytes.size() - pos;
        size_t copied = requested < available ? requested : available;
        if (copied != 0)
            memcpy(buffer, &bytes[pos], copied);
        pos += copied;
        return size == 0 ? 0 : copied / size;
    }
    BOOL32 IsOpen() { return open; }

private:
    std::vector<BYTE> bytes;
    long pos;
    BOOL32 open;
};

static int createMedia(const char *path)
{
    static const BYTE sps[] = { 0x67, 0x42, 0x00, 0x1f, 0xe5, 0x88, 0x68 };
    static const BYTE pps[] = { 0x68, 0xce, 0x06, 0xe2 };
    char *sps64 = CMP4Base::base64Encode((const char *)sps, sizeof(sps));
    char *pps64 = CMP4Base::base64Encode((const char *)pps, sizeof(pps));
    char config[128];
    snprintf(config, sizeof(config), "%s,%s", sps64, pps64);
    delete[] sps64;
    delete[] pps64;

    CMP4Write writer;
    if (writer.Open(path, 0) != 0 ||
        writer.InitVideo(96, CSize(640, 360), config) != 0 ||
        writer.InitAudio(RTP_TYPE_ULAW) != 0)
        return -1;
    BYTE iframe[12] = { 0, 0, 0, 1, 0x65, 0x88 };
    BYTE pframe[12] = { 0, 0, 0, 1, 0x41, 0x9a };
    BYTE audio[160];
    memset(audio, 0xff, sizeof(audio));
    writer.WriteFrame(TRUE, iframe, sizeof(iframe), 0);
    writer.WriteFrame(TRUE, pframe, sizeof(pframe), 3000);
    writer.WriteFrame(TRUE, pframe, sizeof(pframe), 6000);
    writer.WriteFrameEx(FALSE, audio, sizeof(audio), 0);
    writer.WriteFrameEx(FALSE, audio, sizeof(audio), 160);
    writer.WriteFrameEx(FALSE, audio, sizeof(audio), 320);
    return writer.Close();
}

static void testReadInterfaces(const char *path)
{
    CReadFile *file = CReadFile::CreateInstance(path, "rb");
    CHECK("CReadFile create", file != NULL && file->IsOpen());
    CHECK("CReadFile size", file != NULL && file->GetFileSize() > 0);
    delete file;

    MemoryReadFile memory(path);
    CHECK("memory file open", memory.IsOpen());
    CMP4Read reader;
    CHECK("reader attach", reader.Attach(&memory) == 0);
    tagMP4VideoInfo video;
    tagMP4AudioInfo audio;
    CHECK("attached video info", reader.GetVideoInfo(video) == 0 && video.frame_count == 3);
    CHECK("attached audio info", reader.GetAudioInfo(audio) == 0 && audio.frame_count == 3);

    BYTE small[8];
    int cbRead = 99;
    DWORD32 duration = 99;
    int required = reader.ReadAudioFrame(small, sizeof(small), cbRead, duration);
    CHECK("audio small buffer size", required == 160 && cbRead == 0 && duration == 0);
    BYTE frame[1024];
    int audioRead = reader.ReadAudioFrame(frame, sizeof(frame), cbRead, duration);
    printf("     audio read: ret=%d bytes=%d duration=%u current=%u\n",
           audioRead, cbRead, duration, reader.GetCurAudioDuration());
    CHECK("audio read", audioRead == 0 && cbRead == 160 && duration == 160 &&
          reader.GetCurAudioDuration() == 160);
    CHECK("joint seek", reader.Seek(3000) == 0);
    printf("     seek durations: video=%u audio=%u\n",
           reader.GetCurVideoDuration(), reader.GetCurAudioDuration());
    CHECK("video duration after seek", reader.GetCurVideoDuration() == 3600);
    int index = -1, count = -1;
    CHECK("video index query", reader.GetIndexSplNum(1, index, count) == 0 && count == 3);
    CHECK("audio index query", reader.GetIndexSplNum(0, index, count) == 0 && count == 3);
    CHECK("read after attached seek", reader.ReadVideoFrame(frame, sizeof(frame), cbRead, duration) == 0);
    reader.Close();
    CHECK("attached source retained", memory.IsOpen());

    MemoryReadFile closed("/tmp/libmp4_file_that_does_not_exist");
    CHECK("reject closed attachment", reader.Attach(&closed) == -1);
    CHECK("reject null attachment", reader.Attach(NULL) == -1);
}

static void testWriterAttachment()
{
    FILE *file = tmpfile();
    CMP4Write writer;
    CHECK("writer attach", file != NULL && writer.Attach(file) == 0);
    CHECK("writer duplicate attach", writer.Attach(file) == -1);
    writer.Detach();
    CHECK("writer attach after detach", writer.Attach(file) == 0);
    writer.Detach();
    if (file != NULL)
        fclose(file);
}

int main()
{
    char path[128];
    snprintf(path, sizeof(path), "/tmp/test_interfaces_%d.mp4", (int)getpid());
    CHECK("create interface media", createMedia(path) == 0);
    testReadInterfaces(path);
    testWriterAttachment();
    unlink(path);
    printf("\n%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
