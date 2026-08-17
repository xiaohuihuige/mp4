#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

#define __REC__ 1
#include "../inc/libmp4.h"

void DebugTrace(LPCTSTR, ...) {}

struct Nalu {
    const BYTE *data;
    size_t size;
};

static size_t startCode(const BYTE *data, size_t size, size_t pos)
{
    if (pos + 3 <= size && data[pos] == 0 && data[pos + 1] == 0 && data[pos + 2] == 1)
        return 3;
    if (pos + 4 <= size && data[pos] == 0 && data[pos + 1] == 0 &&
        data[pos + 2] == 0 && data[pos + 3] == 1)
        return 4;
    return 0;
}

static std::vector<Nalu> splitAnnexB(const std::vector<BYTE> &bytes)
{
    std::vector<Nalu> nalus;
    size_t pos = 0;
    while (pos < bytes.size()) {
        size_t prefix = startCode(&bytes[0], bytes.size(), pos);
        if (prefix == 0) {
            ++pos;
            continue;
        }
        size_t begin = pos + prefix;
        size_t end = begin;
        while (end < bytes.size() && startCode(&bytes[0], bytes.size(), end) == 0)
            ++end;
        while (end > begin && bytes[end - 1] == 0)
            --end;
        if (end > begin)
            nalus.push_back((Nalu){ &bytes[begin], end - begin });
        pos = end;
    }
    return nalus;
}

int main(int argc, char **argv)
{
    if (argc < 6 || argc > 7) {
        fprintf(stderr, "usage: %s INPUT.h264 OUTPUT.mp4 WIDTH HEIGHT FPS [jcok]\n", argv[0]);
        return 2;
    }
    FILE *file = fopen(argv[1], "rb");
    if (file == NULL)
        return 1;
    fseek(file, 0, SEEK_END);
    long fileSize = ftell(file);
    fseek(file, 0, SEEK_SET);
    std::vector<BYTE> bytes(fileSize);
    if (fileSize <= 0 || fread(&bytes[0], 1, bytes.size(), file) != bytes.size()) {
        fclose(file);
        return 1;
    }
    fclose(file);

    std::vector<Nalu> nalus = splitAnnexB(bytes);
    const Nalu *sps = NULL;
    const Nalu *pps = NULL;
    for (size_t i = 0; i < nalus.size(); ++i) {
        int type = nalus[i].data[0] & 0x1f;
        if (type == 7 && sps == NULL) sps = &nalus[i];
        if (type == 8 && pps == NULL) pps = &nalus[i];
    }
    if (sps == NULL || pps == NULL) {
        fprintf(stderr, "SPS/PPS not found\n");
        return 1;
    }

    char *sps64 = CMP4Base::base64Encode((const char *)sps->data, sps->size);
    char *pps64 = CMP4Base::base64Encode((const char *)pps->data, pps->size);
    char config[4096];
    snprintf(config, sizeof(config), "%s,%s", sps64, pps64);
    delete[] sps64;
    delete[] pps64;

    int width = atoi(argv[3]);
    int height = atoi(argv[4]);
    double fps = atof(argv[5]);
    if (width <= 0 || height <= 0 || fps <= 0.0)
        return 1;

    CMP4Write writer;
    DWORD32 flags = argc == 7 ? MP4_FLAGS_JCOK : 0;
    if (writer.Open(argv[2], flags) != 0 || writer.InitVideo(96, CSize(width, height), config) != 0)
        return 1;
    DWORD32 timestamp = 0;
    DWORD32 step = (DWORD32)(90000.0 / fps + 0.5);
    unsigned frames = 0;
    for (size_t i = 0; i < nalus.size(); ++i) {
        int type = nalus[i].data[0] & 0x1f;
        if (type != 1 && type != 5)
            continue;
        if (writer.WriteFrame(TRUE, (LPBYTE)nalus[i].data, nalus[i].size, timestamp) != 0) {
            writer.Close();
            return 1;
        }
        timestamp += step;
        frames++;
    }
    int result = writer.Close();
    printf("nalus=%u frames=%u sps=%u pps=%u step=%u close=%d\n",
           (unsigned)nalus.size(), frames, (unsigned)sps->size,
           (unsigned)pps->size, step, result);
    return result == 0 && frames != 0 ? 0 : 1;
}
