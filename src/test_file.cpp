#include <stdio.h>
#include <stdlib.h>

#define __REC__ 1
#include "../inc/libmp4.h"

void DebugTrace(LPCTSTR, ...) {}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s FILE.mp4\n", argv[0]);
        return 2;
    }

    CMP4Read reader;
    int result = reader.Open(argv[1]);
    printf("open=%d\n", result);
    if (result != 0)
        return 1;

    tagMP4VideoInfo video;
    result = reader.GetVideoInfo(video);
    printf("video_info=%d type=%d size=%dx%d frames=%u timescale=%u duration=%u fps=%.6f\n",
           result, video.video_type, video.width, video.height, video.frame_count,
           video.timescale, video.duration, video.fps);
    if (result != 0)
        return 1;

    tagMP4AudioInfo audio;
    int audioResult = reader.GetAudioInfo(audio);
    printf("audio_info=%d", audioResult);
    if (audioResult == 0)
        printf(" type=%u frames=%u duration=%u", audio.type, audio.frame_count, audio.duration);
    printf("\n");

    BYTE extra[4096];
    int extraSize = 0;
    int spsResult = reader.GetExtData(eExtData_sps, extra, sizeof(extra), extraSize);
    printf("sps=%d bytes=%d\n", spsResult, extraSize);
    int ppsResult = reader.GetExtData(eExtData_pps, extra, sizeof(extra), extraSize);
    printf("pps=%d bytes=%d\n", ppsResult, extraSize);

    const int capacity = 8 * 1024 * 1024;
    BYTE *frame = new BYTE[capacity];
    unsigned frames = 0;
    unsigned keyframes = 0;
    unsigned long long bytes = 0;
    unsigned long long duration = 0;
    int cbRead = 0;
    DWORD32 sampleDuration = 0;
    while ((result = reader.ReadVideoFrame(frame, capacity, cbRead, sampleDuration)) == 0) {
        if (reader.IsIFrame(reader.GetCurVideoFrame()))
            keyframes++;
        frames++;
        bytes += cbRead;
        duration += sampleDuration;
    }
    printf("video_read frames=%u keyframes=%u bytes=%llu duration=%llu end_result=%d\n",
           frames, keyframes, bytes, duration, result);

    int seekFirst = reader.SeekToFrame(0);
    int readFirst = reader.ReadVideoFrame(frame, capacity, cbRead, sampleDuration);
    int seekLast = reader.SeekToFrame((int)video.frame_count - 1);
    int readLast = reader.ReadVideoFrame(frame, capacity, cbRead, sampleDuration);
    printf("seek first=%d/read=%d last=%d/read=%d\n",
           seekFirst, readFirst, seekLast, readLast);
    delete[] frame;
    reader.Close();

    CMP4Repair repair;
    int repairOpen = repair.Open(argv[1]);
    printf("repair_probe open=%d status=%d\n",
           repairOpen, repairOpen == 0 ? (int)repair.GetMP4FileStatus() : -1);
    repair.Close();

    return frames == video.frame_count && seekFirst == 0 && readFirst == 0 &&
           seekLast == 0 && readLast == 0 ? 0 : 1;
}
