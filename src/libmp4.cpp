/*
 * libmp4.cpp — libmp4.a 重建实现
 *
 * 由 libmp4.o (MIPS32r2 LE, GCC 5.4.0 uclibc, -O2 -g) 反汇编 + DWARF 还原。
 * 对外接口见 ../inc/libmp4.h(原厂头文件, 未改动)。
 * 依据: /tmp/mp4x/{writer_report_part1..3.md, reader_report.md}
 *
 * 注意: BOOL32 在原库中是 unsigned char(1字节), 已由头文件 typedef 保证。
 */

#define __REC__ 1          /* 启用 libmp4.h 的完整类定义 */

#include "../inc/libmp4.h"

#include <unistd.h>
#include <arpa/inet.h>
#include <errno.h>

/* ------------------------------------------------------------------ */
/* 调试输出。弱符号允许固件用自己的日志实现覆盖。                    */
/* ------------------------------------------------------------------ */
void __attribute__((weak)) DebugTrace(LPCTSTR lpszFormat, ...)
{
    char buffer[1024];
    va_list args;
    va_start(args, lpszFormat);
    vsprintf(buffer, lpszFormat, args);
    va_end(args);
    printf("%s", buffer);
    putchar('\n');
}

#ifndef ASSERT
#define ASSERT(x)  do{if(x){}else{DebugTrace("###ASSERT Fail:%s (File:[%s:%d])\n",#x,__FILE__,__LINE__);}}while(0)
#endif

/* 原库使用的 fwrite 封装(与固件 utils.h 一致, 语义等同 fwrite) */
static size_t system_fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream)
{
    return fwrite(ptr, size, nmemb, stream);
}

/* AMR-NB 各压缩模式帧负载字节数(模式0-7), 原库 .data 中的静态表 */
WORD CMP4Trak::m_amr_packed_size[8] = { 12, 13, 15, 17, 19, 20, 26, 31 };

/* ------------------------------------------------------------------ */
/* CReadFile — 文件读取封装                                            */
/* ------------------------------------------------------------------ */

size_t CReadFile::fread(void *buffer, size_t size, size_t count)
{
    ASSERT(m_hFile);
    return ::fread(buffer, size, count, m_hFile);
}

/* ------------------------------------------------------------------ */
/* CBitStream — 位流读写                                               */
/* ------------------------------------------------------------------ */

CBitStream::CBitStream()
{
    m_pBitStream = NULL;
    m_cbBitStream = 0;
    m_nBitPos = 0;
    m_byBuf = NULL;
}

CBitStream::~CBitStream()
{
    UnInit();
}

BOOL32 CBitStream::Init(const char *pszHex, int cbLen)
{
    if (pszHex == NULL)
        return FALSE;
    if (cbLen < 0)
        cbLen = strlen(pszHex);
    ASSERT(cbLen < 4096);
    ASSERT((cbLen % 2) == 0);
    if (cbLen >= 4096 || (cbLen % 2) != 0)
        return FALSE;

    UnInit();
    int cbByte = cbLen / 2;
    m_byBuf = new BYTE[cbByte];
    memset(m_byBuf, 0, cbByte);
    for (int i = 0; i < cbByte; i++) {
        char hex[3] = { pszHex[i * 2], pszHex[i * 2 + 1], 0 };
        m_byBuf[i] = (BYTE)strtol(hex, NULL, 16);
    }
    m_pBitStream = m_byBuf;
    m_cbBitStream = cbByte * 8;
    m_nBitPos = 0;
    return TRUE;
}

BOOL32 CBitStream::Init(LPBYTE pBitStream, int cbBit, int nBitPos)
{
    UnInit();

    ASSERT(pBitStream);
    ASSERT(cbBit > 0);
    ASSERT(nBitPos <= cbBit);

    m_pBitStream = pBitStream;
    m_cbBitStream = cbBit;
    m_nBitPos = nBitPos;

    return nBitPos < cbBit;
}

void CBitStream::UnInit()
{
    if (m_byBuf) {
        delete[] m_byBuf;
        m_byBuf = NULL;
    }
    m_pBitStream = NULL;
    m_cbBitStream = 0;
    m_nBitPos = 0;
}

UINT CBitStream::Read(int nBit)
{
    ASSERT(nBit <= 32);

    UINT dwValue = 0;
    while (nBit > 0) {
        int cbThis = 8 - (m_nBitPos % 8);
        if (cbThis > nBit)
            cbThis = nBit;

        BYTE byMask = (BYTE)(0xFF >> (8 - cbThis));
        BYTE by = (BYTE)((m_pBitStream[m_nBitPos / 8] >> (8 - (m_nBitPos % 8) - cbThis)) & byMask);

        dwValue = (dwValue << cbThis) | by;
        m_nBitPos += cbThis;
        nBit -= cbThis;
    }
    return dwValue;
}

UINT CBitStream::Peek(int nBit)
{
    UINT nSave = m_nBitPos;
    UINT dwValue = Read(nBit);
    m_nBitPos = nSave;
    return dwValue;
}

BOOL32 CBitStream::SkipBit(int nBit)
{
    m_nBitPos += nBit;
    return m_nBitPos < m_cbBitStream;
}

BOOL32 CBitStream::SetBit(UINT nBitPos, BOOL32 bSet)
{
    ASSERT(nBitPos < (UINT)m_cbBitStream);

    UINT nBytePos = nBitPos / 8;
    UINT nOffset = nBitPos % 8;
    BYTE byMask = (BYTE)(0x80 >> nOffset);

    if (bSet)
        m_pBitStream[nBytePos] |= byMask;
    else
        m_pBitStream[nBytePos] &= ~byMask;

    return TRUE;
}

BOOL32 CBitStream::WriteBit(UINT nBitPos, UINT nValue, int cbBit)
{
    ASSERT(cbBit <= 32);

    int i;
    for (i = 0; i < cbBit; i++) {
        UINT n = nBitPos + i;
        BOOL32 bSet = (nValue >> (cbBit - 1 - i)) & 1;
        SetBit(n, bSet);
    }
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* CMpeg4BitStream — MPEG4 Visual Object Sequence / VOL 解析           */
/* ------------------------------------------------------------------ */

static char GetHexVal(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return 0;
}

static char GetHex(char ch)
{
    return GetHexVal(ch);
}

#define MPEG4_VISUAL_OBJECT_SEQUENCE_START_CODE 0x000001B0
#define MPEG4_VISUAL_OBJECT_SEQUENCE_END_CODE   0x000001B1
#define MPEG4_VISUAL_OBJECT_START_CODE          0x000001B5
#define MPEG4_VIDEO_OBJECT_START_CODE           0x00000100
#define MPEG4_VIDEO_OBJECT_LAYER_START_CODE     0x00000120

UINT CMpeg4BitStream::next_bits(int nBit)
{
    return Peek(nBit);
}

int CMpeg4BitStream::next_start_code()
{
    while (m_nBitPos < m_cbBitStream) {
        if ((m_nBitPos % 8) == 0) {
            DWORD32 dw = Peek(32);
            if (dw == MPEG4_VISUAL_OBJECT_SEQUENCE_START_CODE
             || dw == MPEG4_VISUAL_OBJECT_SEQUENCE_END_CODE
             || dw == MPEG4_VISUAL_OBJECT_START_CODE
             || (dw & 0xFFFFFF00) == MPEG4_VIDEO_OBJECT_START_CODE
             || (dw & 0xFFFFFFF0) == MPEG4_VIDEO_OBJECT_LAYER_START_CODE)
                return 0;
        }
        m_nBitPos++;
    }
    return -1;
}

bool CMpeg4BitStream::bytealigned()
{
    return (m_nBitPos % 8) == 0;
}

int CMpeg4BitStream::Parse_VisualObjectSequence()
{
    ASSERT(next_bits(32) == MPEG4_VISUAL_OBJECT_SEQUENCE_START_CODE);
    SkipBit(32);
    Read(8);                       /* profile_and_level_indication */
    if (next_start_code() != 0)
        return -1;
    if (next_bits(32) == MPEG4_VISUAL_OBJECT_START_CODE)
        return Parse_VisualObject();
    return VideoObjectLayer();
}

int CMpeg4BitStream::Parse_VisualObject()
{
    ASSERT(next_bits(32) == MPEG4_VISUAL_OBJECT_START_CODE);
    SkipBit(32);

    if (Read(1))                  /* is_visual_object_identifier */
        SkipBit(7);               /* verid + priority */
    UINT visualObjectType = Read(4);
    if (visualObjectType == 1 && Read(1))
        Parse_video_signal_type();
    if (next_start_code() != 0)
        return -1;
    return VideoObjectLayer();
}

int CMpeg4BitStream::Parse_video_signal_type()
{
    SkipBit(3);                   /* video_format */
    SkipBit(1);                   /* video_range */
    if (Read(1))                  /* colour_description */
        SkipBit(24);
    return 0;
}

int CMpeg4BitStream::VideoObjectLayer()
{
    /* 跳到 video_object_layer_start_code */
    if (next_start_code() != 0)
        return -1;
    ASSERT((next_bits(32) & 0xFFFFFFF0) == MPEG4_VIDEO_OBJECT_LAYER_START_CODE);
    SkipBit(32);

    SkipBit(1);                   /* random_accessible_vol */
    UINT objectType = Read(8);
    UINT verid = 1;

    if (Read(1)) {              /* is_object_layer_identifier */
        verid = Read(4);
        SkipBit(3);             /* video_object_layer_priority */
    }
    UINT aspectRatio = Read(4);
    if (aspectRatio == 15)
        SkipBit(16);             /* par_width + par_height */

    if (Read(1)) {               /* vol_control_parameters */
        SkipBit(2);              /* chroma_format */
        SkipBit(1);              /* low_delay */
        if (Read(1)) {           /* vbv_parameters */
            SkipBit(15); SkipBit(1);
            SkipBit(15); SkipBit(1);
            SkipBit(15); SkipBit(1);
            SkipBit(3);  SkipBit(11); SkipBit(1);
            SkipBit(15); SkipBit(1);
        }
    }

    UINT shape = Read(2);
    if (shape == 3 && verid != 1)
        SkipBit(4);              /* video_object_layer_shape_extension */
    SkipBit(1);                 /* marker_bit */
    UINT timeResolution = Read(16);
    SkipBit(1);                 /* marker_bit */
    if (Read(1)) {               /* fixed_vop_rate */
        int bits = 1;
        UINT value = timeResolution > 0 ? timeResolution - 1 : 0;
        while (value >>= 1)
            bits++;
        SkipBit(bits);
    }

    if (shape == 0) {            /* rectangular VOL */
        SkipBit(1);              /* marker_bit */
        SkipBit(13);             /* width */
        SkipBit(1);
        SkipBit(13);             /* height */
        SkipBit(1);
    }

    if (Read(1))                 /* interlaced */
        (void)0;
    SkipBit(1);                  /* obmc_disable */

    UINT spriteEnable = Read(verid == 1 ? 1 : 2);
    if (spriteEnable == 1 || spriteEnable == 2) {
        if (spriteEnable != 2) {
            SkipBit(13); SkipBit(1); SkipBit(13); SkipBit(1);
            SkipBit(13); SkipBit(1); SkipBit(13); SkipBit(1);
        }
        SkipBit(6);              /* sprite_warping_points */
        SkipBit(2);              /* sprite_warping_accuracy */
        SkipBit(1);              /* sprite_brightness_change */
        if (spriteEnable != 2)
            SkipBit(1);          /* low_latency_sprite_enable */
    }

    if (verid != 1 && shape != 0)
        SkipBit(1);              /* sadct_disable */
    if (Read(1)) {               /* not_8_bit */
        SkipBit(4);              /* quant_precision */
        SkipBit(4);              /* bits_per_pixel */
    }
    if (shape == 3) {
        SkipBit(1); SkipBit(1); SkipBit(1);
    }
    if (Read(1)) {               /* quant_type */
        if (Read(1)) {
            for (int i = 0; i < 64 && Read(8) != 0; i++) {}
        }
        if (Read(1)) {
            for (int i = 0; i < 64 && Read(8) != 0; i++) {}
        }
    }
    if (verid != 1)
        SkipBit(1);              /* quarter_sample */
    SkipBit(1);                  /* complexity_estimation_disable */
    SkipBit(1);                  /* resync_marker_disable */
    if (Read(1)) {               /* data_partitioned */
        SkipBit(1);              /* reversible_vlc */
    }
    if (verid != 1) {
        SkipBit(1);              /* newpred_enable */
        SkipBit(1);              /* reduced_resolution_vop_enable */
    }
    (void)objectType;
    return 0;
}

int CMpeg4BitStream::Parse()
{
    if (m_pBitStream == NULL)
        return -1;
    if (next_start_code() != 0)
        return -1;
    if (next_bits(32) != MPEG4_VISUAL_OBJECT_SEQUENCE_START_CODE)
        return -1;
    return Parse_VisualObjectSequence();
}

/* ------------------------------------------------------------------ */
/* CMP4Base — 写入原语                                                 */
/* ------------------------------------------------------------------ */

CMP4Base::CMP4Base()
{
    m_hFile = NULL;
}

CMP4Base::~CMP4Base()
{
}

unsigned CMP4Base::addByte(unsigned char byte)
{
    ASSERT(m_hFile);
    fputc(byte, m_hFile);
    return 1;
}

unsigned CMP4Base::addWord(unsigned word)
{
    addByte(word >> 24);
    addByte((word >> 16) & 0xFF);
    addByte((word >> 8) & 0xFF);
    addByte(word & 0xFF);
    return 4;
}

unsigned CMP4Base::addHalfWord(unsigned short halfWord)
{
    addByte(halfWord >> 8);
    addByte(halfWord & 0xFF);
    return 2;
}

unsigned CMP4Base::addZeroWords(unsigned numWords)
{
    unsigned i;
    for (i = 0; i < numWords; i++)
        addWord(0);
    return numWords * 4;
}

unsigned CMP4Base::add4ByteString(char const *str)
{
    addByte(str[0]);
    addByte(str[1]);
    addByte(str[2]);
    addByte(str[3]);
    return 4;
}

long CMP4Base::addAtomHeader(char const *atomName)
{
    addWord(0);
    add4ByteString(atomName);
    return 8;
}

unsigned CMP4Base::addArbitraryString(char const *str, Boolean oneByteLength)
{
    unsigned size = 0;
    if (oneByteLength) {
        unsigned l = strlen(str);
        ASSERT(l < 256);
        addByte(l);
        size += 1;
    }
    while (*str) {
        size += addByte(*str);
        str++;
    }
    return size;
}

void CMP4Base::setWord(unsigned filePosn, unsigned size)
{
    long curPosn = ftell(m_hFile);
    fseek(m_hFile, filePosn, SEEK_SET);
    addWord(size);
    fseek(m_hFile, curPosn, SEEK_SET);
}

void CMP4Base::ModifyByte(unsigned filePosn, BYTE newValue)
{
    long curPosn = ftell(m_hFile);
    fseek(m_hFile, filePosn, SEEK_SET);
    fputc(newValue, m_hFile);
    fseek(m_hFile, curPosn, SEEK_SET);
}

int CMP4Base::gettimeofday(struct timeval *tp)
{
    ::gettimeofday(tp, NULL);
    return 0;
}

eMpeg4FrameType CMP4Base::GetMpeg4FrameType(LPBYTE pData)
{
    DWORD32 dwStartCode = *(DWORD32 *)pData;    /* 小端读, 起始码 00 00 01 xx */
    if (dwStartCode == 0xb3010000)
        return eMpeg4_IFrame;
    if (dwStartCode == 0xb0010000)
        return eMpeg4_IFrame;
    if (dwStartCode == 0xb6010000) {
        int nVOPType = pData[4] >> 6;
        if (nVOPType == 0)
            return eMpeg4_IFrame;
        if (nVOPType == 1)
            return eMpeg4_PFrame;
        if (nVOPType == 2)
            return eMpeg4_BFrame;
    }
    return eMpeg4_errFrame;
}

const char *CMP4Base::GetMpeg4FrameTypeDesc(LPBYTE pData)
{
    static const char *szDesc[] = { "err frame", "I Frame", "P Frame", "B Frame" };
    eMpeg4FrameType t = GetMpeg4FrameType(pData);
    if ((unsigned)t > 3)
        return "invalid mpeg4 frame";
    return szDesc[t];
}

unsigned char *CMP4Base::base64Decode(char *in, unsigned &resultSize,
                                      Boolean trimTrailingZeros)
{
    static char decodeTable[256];
    static Boolean haveInited = FALSE;

    if (!haveInited) {
        int i;
        for (i = 0; i < 256; i++)
            decodeTable[i] = (char)0x80;
        for (i = 'A'; i <= 'Z'; i++)
            decodeTable[i] = (char)(i - 'A');
        for (i = 'a'; i <= 'z'; i++)
            decodeTable[i] = (char)(i - 'a' + 26);
        for (i = '0'; i <= '9'; i++)
            decodeTable[i] = (char)(i - '0' + 52);
        decodeTable['+'] = 62;
        decodeTable['/'] = 63;
        haveInited = TRUE;
    }

    if (in == NULL) {
        resultSize = 0;
        return NULL;
    }

    unsigned inLen = strlen(in);
    unsigned maxResultSize = 3 * ((inLen + 3) / 4);
    unsigned char *result = new unsigned char[maxResultSize ? maxResultSize : 1];
    unsigned out = 0;
    unsigned quartet = 0;
    unsigned quartetSize = 0;

    for (unsigned i = 0; i < inLen; i++) {
        unsigned char ch = (unsigned char)in[i];
        if (ch == '=')
            break;
        signed char value = (signed char)decodeTable[ch];
        if (value < 0)
            continue;
        quartet = (quartet << 6) | (unsigned)value;
        quartetSize++;
        if (quartetSize == 4) {
            result[out++] = (BYTE)(quartet >> 16);
            result[out++] = (BYTE)(quartet >> 8);
            result[out++] = (BYTE)quartet;
            quartet = 0;
            quartetSize = 0;
        }
    }

    if (quartetSize == 2) {
        result[out++] = (BYTE)(quartet >> 4);
    } else if (quartetSize == 3) {
        result[out++] = (BYTE)(quartet >> 10);
        result[out++] = (BYTE)(quartet >> 2);
    }

    if (trimTrailingZeros)
        while (out > 0 && result[out - 1] == 0)
            --out;

    resultSize = out;
    return result;
}

char *CMP4Base::base64Encode(char const *orig, unsigned origLength)
{
    static char const base64Char[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    if (orig == NULL)
        return NULL;

    unsigned const numOrig24BitValues = origLength / 3;
    Boolean havePadding = origLength > numOrig24BitValues * 3;
    Boolean havePadding2 = origLength == numOrig24BitValues * 3 + 2;
    unsigned const numResultChars = 4 * (numOrig24BitValues + havePadding);

    char *result = new char[numResultChars + 1];

    unsigned i;
    for (i = 0; i < numOrig24BitValues; ++i) {
        result[4 * i + 0] = base64Char[(unsigned char)orig[3 * i] >> 2];
        result[4 * i + 1] = base64Char[(((unsigned char)orig[3 * i] & 0x3) << 4) | ((unsigned char)orig[3 * i + 1] >> 4)];
        result[4 * i + 2] = base64Char[(((unsigned char)orig[3 * i + 1] & 0xF) << 2) | ((unsigned char)orig[3 * i + 2] >> 6)];
        result[4 * i + 3] = base64Char[(unsigned char)orig[3 * i + 2] & 0x3F];
    }

    if (havePadding) {
        result[4 * i + 0] = base64Char[(unsigned char)orig[3 * i] >> 2];
        if (havePadding2) {
            result[4 * i + 1] = base64Char[(((unsigned char)orig[3 * i] & 0x3) << 4) | ((unsigned char)orig[3 * i + 1] >> 4)];
            result[4 * i + 2] = base64Char[((unsigned char)orig[3 * i + 1] & 0xF) << 2];
        } else {
            result[4 * i + 1] = base64Char[((unsigned char)orig[3 * i] & 0x3) << 4];
            result[4 * i + 2] = '=';
        }
        result[4 * i + 3] = '=';
    }

    result[numResultChars] = '\0';
    return result;
}

/* ------------------------------------------------------------------ */
/* CMP4Trak                                                            */
/* ------------------------------------------------------------------ */

CMP4Trak::CMP4Trak()
{
    m_stsz_count = 0;
    m_trakid = 0;
    m_timescale = 0;
    m_duration = 0;
    m_szVideo = CSize(0, 0);
    memset(m_handlerType, 0, sizeof(m_handlerType));
    m_pMP4Write = NULL;
    m_dwFrameIndex = 0;
    m_nFirstChunk = 0;
    m_dwTickRTPLast = 0;
    m_type = 0;
    m_fmtp_spropparametersets = NULL;
    m_bH264IFrame = FALSE;
    m_amr_ft = 0;
    m_dwRTPTimeStamp = 0;
    m_bH265 = FALSE;
    m_bSavedIFrame = FALSE;
}

CMP4Trak::~CMP4Trak()
{
    Empty();
}

void CMP4Trak::Empty()
{
    unsigned i;
    for (i = 0; i < m_lst_stts.size(); i++)
        delete m_lst_stts[i];
    m_lst_stts.clear();

    for (i = 0; i < m_lst_stsc.size(); i++)
        delete m_lst_stsc[i];
    m_lst_stsc.clear();

    m_lst_stco.clear();
    m_lst_stss.clear();
    m_lst_stsz.clear();

    if (m_fmtp_spropparametersets) {
        free(m_fmtp_spropparametersets);
        m_fmtp_spropparametersets = NULL;
    }
}

int CMP4Trak::InitAudioTrakInfo(DWORD32 type, const char *handlerType, DWORD32 timescale)
{
    ASSERT(m_pMP4Write);
    ASSERT(type);
    ASSERT(strlen(handlerType) == sizeof(m_handlerType));

    m_trakid = type;
    memcpy(m_handlerType, handlerType, 4);
    m_timescale = timescale;
    m_hFile = m_pMP4Write->m_hFile;
    m_type = type;
    return 0;
}

int CMP4Trak::InitVideoTrakInfo(DWORD32 type, const char *handlerType, CSize szVideo,
                                const char *sprop_parameter_sets, DWORD32 timescale)
{
    if (szVideo.cx == 0 && szVideo.cy == 0)
        szVideo = CSize(720, 576);

    ASSERT(m_pMP4Write);
    ASSERT(type);
    ASSERT(strlen(handlerType) == sizeof(m_handlerType));
    ASSERT((m_trakid & 0xFF) == m_trakid);

    m_trakid = type;
    memcpy(m_handlerType, handlerType, 4);
    m_szVideo = szVideo;
    m_timescale = timescale;
    m_type = type;
    m_hFile = m_pMP4Write->m_hFile;

    ASSERT(!m_fmtp_spropparametersets);

    if (sprop_parameter_sets == NULL || sprop_parameter_sets[0] == '\0')
        return 0;

    char buf[1024];
    memset(buf, 0, sizeof(buf));
    strcpy(buf, sprop_parameter_sets);

    char *p = strstr(buf, ";HEVC");
    if (p) {
        m_bH265 = TRUE;
        *p = '\0';
    }

    m_fmtp_spropparametersets = _strdup(buf);
    DebugTrace("m_fmtp_spropparametersets=[%s]", m_fmtp_spropparametersets);
    return 0;
}

int CMP4Trak::PreClose()
{
    if (m_dwFrameIndex == 0)
        return 0;

    ASSERT(m_lst_stsz.size() > 0);

    if (IsVideoTrak())
        OnNewDuration(m_timescale / 100);   /* 收尾补 1 帧 duration(90000/100=900) */
    else if (m_type == 0)
        OnNewDuration(m_lst_stsz[0]);
    else
        OnNewDuration(160);                 /* amr: 20ms */

    return 0;
}

void CMP4Trak::OnNewDuration(DWORD32 dwDurationLastFrame)
{
    if (IsVideoTrak()) {
        if (dwDurationLastFrame >= 900001) {
            DebugTrace("######### dwDurationLastFrame=%d", dwDurationLastFrame);
            dwDurationLastFrame = 3600;     /* 异常大 duration 按 1 帧@25fps */
        }
    }

    m_duration += dwDurationLastFrame;

    if (m_lst_stts.size() > 0) {
        tagMP4Node_stts *pNode = m_lst_stts[m_lst_stts.size() - 1];
        if (pNode && pNode->SampleDuration == dwDurationLastFrame) {
            pNode->SampleCount++;
            return;
        }
    }

    tagMP4Node_stts *pNode = new tagMP4Node_stts;
    pNode->SampleCount = 1;
    pNode->SampleDuration = dwDurationLastFrame;
    m_lst_stts.push_back(pNode);
}

BOOL32 CMP4Trak::IsIFrame(LPBYTE pData)
{
    ASSERT(IsVideoTrak());

    if (IsH265())
        return IsH265IFrame(pData);
    if (IsH264())
        return IsH264IFrame(pData);
    return GetMpeg4FrameType(pData) == eMpeg4_IFrame;
}

/* ---------------- trak atom 写出 ---------------- */

long CMP4Trak::addAtom_trak()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("trak");
    addAtom_tkhd();
    addAtom_mdia();
    long sz = ftell(m_hFile) - size;
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_tkhd()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("tkhd");

    struct timeval tv;
    gettimeofday(&tv);
    unsigned s = (unsigned)tv.tv_sec + 0x7C254000;  /* mac epoch */

    addWord((m_pMP4Write->m_dwFlags & MP4F_ULAW) ? 0x0000000F : 0x00000001);
    addWord(s);                                     /* creation */
    addWord(s);                                     /* modification */
    addWord(m_trakid);                              /* track id */
    addWord(0);                                     /* reserved */
    addWord((m_duration / m_timescale) * 600);      /* duration @ movie 600Hz */
    addWord(0);                                     /* reserved */
    addWord(0);                                     /* reserved */
    if (IsVideoTrak())
        addWord(0x00000000);                        /* video: layer/alt/volume 全 0 */
    else
        addWord(0x00010000);                        /* audio: volume 0x0100 */
    addWord(0x00010000);                            /* matrix */
    addWord(0);
    addWord(0);
    addWord(0);
    addWord(0x00010000);
    addWord(0);
    addWord(0);
    addWord(0x40000000);
    if (IsVideoTrak()) {
        addWord(m_szVideo.cx << 16);                /* width 16.16 */
        addWord(m_szVideo.cy << 16);                /* height 16.16 */
    } else {
        addWord(0);
        addWord(0);
    }

    long sz = ftell(m_hFile) - size;
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_mdia()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("mdia");
    addAtom_mdhd();
    addAtom_hdlr();
    addAtom_minf();
    long sz = ftell(m_hFile) - size;
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_mdhd()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("mdhd");
    addWord(0);                             /* version+flags */

    struct timeval tv;
    gettimeofday(&tv);
    unsigned s = (unsigned)tv.tv_sec + 0x7C254000;

    addWord(s);                             /* creation */
    addWord(s);                             /* modification */
    addWord(m_timescale);
    addWord(m_duration);
    addByte(0); addByte(0);                 /* language */
    addByte(0); addByte(0);                 /* predefined */

    setWord(size, 0x20);
    return 0x20;
}

long CMP4Trak::addAtom_hdlr()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("hdlr");

    addWord(0);                             /* version+flags */
    if (m_type == 0)                        /* ulaw: quicktime 风格 */
        add4ByteString("mhlr");
    else
        addWord(0);                         /* 其他: 空 component type */
    add4ByteString(m_handlerType);          /* vide / soun */
    if (m_type == 0) {
        add4ByteString("appl");
        addZeroWords(2);                    /* flags + mask */
        addArbitraryString("Apple Sound Media Handler", TRUE);
    } else {
        for (int i = 0; i < 12; i++)
            addByte(0);
        addByte(0);
    }

    long sz = 8 + 4;
    sz += m_type == 0 ? 4 : 4;
    sz += 4;
    sz += m_type == 0 ? (4 + 8 + 1 + strlen("Apple Sound Media Handler"))
                      : (12 + 1);

    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_minf()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("minf");

    if (IsVideoTrak())
        addAtom_vmhd();
    else
        addAtom_smhd();
    addAtom_dinf();
    addAtom_stbl();

    long sz = ftell(m_hFile) - size;
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_vmhd()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("vmhd");
    addWord(1);                             /* version 0 + flags 1 */

    if (IsH264()) {
        /* opcolor 0x8000 x3 */
        addWord(0x80008000);
        addWord(0x80008000);
    } else {
        for (int i = 0; i < 8; i++)
            addByte(0);
    }

    setWord(size, 20);
    return 20;
}

long CMP4Trak::addAtom_smhd()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("smhd");
    addWord(0);
    addWord(0);
    setWord(size, 16);
    return 16;
}

long CMP4Trak::addAtom_dref()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("dref");
    addWord(0);                             /* version+flags */
    addWord(1);                             /* entry count */
    addWord(0x0C);                          /* 子 box size */
    add4ByteString("url ");
    addWord(1);                             /* self-contained */
    setWord(size, 28);
    return 28;
}

long CMP4Trak::addAtom_dinf()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("dinf");
    long sz = addAtom_dref();
    setWord(size, 8 + sz);
    return 8 + sz;
}

long CMP4Trak::addAtom_stbl()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("stbl");
    addAtom_stsd();
    addAtom_stts();
    addAtom_stsc();
    addAtom_stsz();
    addAtom_stco();
    addAtom_stss();
    long sz = ftell(m_hFile) - size;
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_stsd()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("stsd");
    addWord(0);                             /* version+flags */
    addWord(1);                             /* entry count */
    long sz = 16;

    if (IsVideoTrak()) {
        if (m_fmtp_spropparametersets) {
            if (m_bH265)
                addAtom_hvc1();
            else
                addAtom_avc1();
        } else if (m_trakid == 26) {        /* MJPG rtp payload type */
            addAtom_mjpa();
        } else {
            addAtom_mp4v();
        }
    } else {
        if (m_type == 0 || m_type == 8)     /* ulaw / alaw */
            addAtom_ulaw();
        else
            addAtom_samr();
    }

    sz = ftell(m_hFile) - size;             /* 按实际字节数回填 */
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_stts()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("stts");
    addWord(0);
    addWord(m_lst_stts.size());
    long sz = 16;
    for (unsigned i = 0; i < m_lst_stts.size(); i++) {
        addWord(m_lst_stts[i]->SampleCount);
        addWord(m_lst_stts[i]->SampleDuration);
        sz += 8;
    }
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_stss()
{
    if (!IsVideoTrak() || m_trakid == 26)   /* mjpg 全 I 帧不写 stss */
        return 0;

    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("stss");
    addWord(0);
    addWord(m_lst_stss.size());
    for (unsigned i = 0; i < m_lst_stss.size(); i++) {
        addWord(m_lst_stss[i]);
    }
    long sz = ftell(m_hFile) - size;
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_stsc()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("stsc");
    addWord(0);
    addWord(m_lst_stsc.size());
    for (unsigned i = 0; i < m_lst_stsc.size(); i++) {
        addWord(m_lst_stsc[i]->FirstChunk);
        addWord(m_lst_stsc[i]->SamplesPerChunk);
        addWord(m_lst_stsc[i]->SampleDescriptionID);
    }
    long sz = ftell(m_hFile) - size;
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_stsz()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("stsz");
    addWord(0);                             /* version+flags */

    /* 是否所有 sample 尺寸一致 */
    BOOL32 bUniform = TRUE;
    DWORD32 dwLastSize = 0;
    for (unsigned i = 0; i < m_lst_stsz.size(); i++) {
        if (m_lst_stsz[i] == 0)
            continue;
        if (dwLastSize == 0) {
            dwLastSize = m_lst_stsz[i];
            continue;
        }
        if (m_lst_stsz[i] != dwLastSize) {
            bUniform = FALSE;
            break;
        }
    }

    /* 标准 stsz: sample_size + sample_count [+ 变长表]
     * uniform 时 sample_size = 固定值, 否则 0 + 每帧大小表 */
    DWORD32 dwCount = IsAudioTrak() ? m_stsz_count
                                    : (DWORD32)m_lst_stsz.size();
    if (bUniform && m_lst_stsz.size() > 0)
        addWord(dwLastSize);                /* 固定 sample size */
    else
        addWord(0);
    addWord(dwCount);

    if (!bUniform) {
        for (unsigned i = 0; i < m_lst_stsz.size(); i++) {
            addWord(m_lst_stsz[i]);
        }
    }

    long sz = ftell(m_hFile) - size;
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_stco()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("stco");
    addWord(0);
    addWord(m_lst_stco.size());
    for (unsigned i = 0; i < m_lst_stco.size(); i++) {
        addWord(m_lst_stco[i]);
    }
    long sz = ftell(m_hFile) - size;
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_samr()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("samr");

    for (int i = 0; i < 6; i++) addByte(0);     /* reserved */
    addByte(0); addByte(1);                     /* data_ref_index */
    addWord(0);
    addWord(0);
    addByte(0);
    addByte(2);                                 /* channels? */
    addByte(0);
    addByte(0x10);                              /* samplesize 16 */
    addWord(0);
    addByte(0x1F);                              /* 31 */
    addByte(0x40);                              /* 64 */
    addByte(0); addByte(0);
    addWord(0x11);                              /* 17 */
    add4ByteString("damr");
    add4ByteString("JCO ");
    addByte(1);
    addByte(0);
    addByte(0x80);
    addByte(0);
    addByte(1);

    long sz = 8 + 6 + 2 + 4 + 4 + 1 + 1 + 1 + 1 + 4 + 1 + 1 + 1 + 1 + 4
            + 4 + 4 + 1 + 1 + 1 + 1 + 1;
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_ulaw()
{
    long size = ftell(m_hFile);

    addWord(0);
    add4ByteString(m_type == RTP_TYPE_ALAW ? "alaw" : "ulaw");
    addWord(0);                                 /* version+flags */
    addWord(1);                                 /* data_ref_index */
    addWord(0);
    addWord(0);
    addByte(0);
    addByte(1);                                 /* channels */
    addByte(0);
    addByte(0x10);                              /* samplesize 16 */
    addWord(0xFFFE0000);                        /* samplerate 16.16 */
    ASSERT(m_timescale == 8000);
    addWord(m_timescale << 16);

    long sz = 8 + 4 + 4 + 4 + 4 + 4 + 4 + 4;
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_avc1()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("avc1");
    addWord(0);
    addWord(1);                                 /* data_ref_index */
    addWord(0);
    add4ByteString("appl");
    addWord(0);
    addWord(0);
    addWord((m_szVideo.cx << 16) | (m_szVideo.cy & 0xFFFF));
    addWord(0x00480000);                        /* horiz dpi 72 */
    addWord(0x00480000);                        /* vert dpi 72 */
    addWord(0);
    addWord(0x00010548);
    addWord(0x2E323634);                        /* ".264" */
    for (int i = 0; i < 6; i++) addWord(0);
    addWord(0x18);                              /* depth 24 */
    addByte(0xFF); addByte(0xFF);
    addAtom_avcC();
    long sz = ftell(m_hFile) - size;
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_hvc1()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("hvc1");
    addWord(0);
    addWord(1);
    addWord(0);
    add4ByteString("appl");
    addWord(0);
    addWord(0);
    addWord((m_szVideo.cx << 16) | (m_szVideo.cy & 0xFFFF));
    addWord(0x00480000);
    addWord(0x00480000);
    addWord(0);
    addWord(0x00010548);
    addWord(0x2E323635);                        /* ".265" */
    for (int i = 0; i < 6; i++) addWord(0);
    addWord(0x18);
    addByte(0xFF); addByte(0xFF);
    addAtom_hvcC();
    long sz = ftell(m_hFile) - size;
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_avcC()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("avcC");

    ASSERT(m_fmtp_spropparametersets);
    char *pDup = _strdup(m_fmtp_spropparametersets);
    if (pDup == NULL)
        return 0;

    unsigned spsCount = 0, ppsCount = 0;
    int cbSep = strcspn(pDup, ",");
    char *pPpsStr = pDup + cbSep + 1;
    pDup[cbSep] = '\0';
    unsigned char *pSps = base64Decode(pDup, spsCount, FALSE);
    unsigned char *pPps = base64Decode(pPpsStr, ppsCount, FALSE);

    addByte(1);                                 /* configurationVersion */
    addByte(spsCount > 1 ? pSps[1] : 0);         /* AVCProfileIndication */
    addByte(spsCount > 2 ? pSps[2] : 0);         /* profile_compatibility */
    addByte(spsCount > 3 ? pSps[3] : 0);         /* AVCLevelIndication */
    addByte(0xFF);                              /* reserved + lengthSizeMinusOne=3 */
    addByte(spsCount ? 0xE1 : 0xE0);
    if (spsCount) {
        addByte((spsCount >> 8) & 0xFF);
        addByte(spsCount & 0xFF);
        for (unsigned i = 0; i < spsCount; i++)
            addByte(pSps[i]);
    }
    if (ppsCount) {
        addByte(1);                         /* numOfPictureParameterSets */
        addByte((ppsCount >> 8) & 0xFF);    /* pps 长度 */
        addByte(ppsCount & 0xFF);
        for (unsigned i = 0; i < ppsCount; i++)
            addByte(pPps[i]);
    }

    if (pSps) delete[] pSps;
    if (pPps) delete[] pPps;
    free(pDup);

    long sz = ftell(m_hFile) - size;
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_hvcC()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("hvcC");

    /* 固定配置头(与原库字节一致) */
    addByte(1);
    addByte(0);
    addWord(0xFFFFFFFF);
    addWord(0xFFFFFFFF);
    addByte(0xFF);
    addByte(0xFF);
    addByte(0x00);
    addByte(0xF0);
    addByte(0x00);
    addByte(0xFC);
    addByte(0xFC);
    addByte(0xF8);
    addByte(0xF8);
    addByte(0x00);
    addByte(0x00);
    addByte(3);
    addByte(3);

    ASSERT(m_fmtp_spropparametersets);
    char *pDup = _strdup(m_fmtp_spropparametersets);
    if (pDup == NULL)
        return 0;

    unsigned vpsCount = 0, spsCount = 0, ppsCount = 0;
    int cbSep1 = strcspn(pDup, ",");
    char *p2 = pDup + cbSep1 + 1;
    int cbSep2 = strcspn(p2, ",");
    pDup[cbSep1] = '\0';
    p2[cbSep2] = '\0';
    unsigned char *vps = base64Decode(pDup, vpsCount, FALSE);
    unsigned char *sps = base64Decode(p2, spsCount, FALSE);
    unsigned char *pps = base64Decode(p2 + cbSep2 + 1, ppsCount, FALSE);

    ASSERT(vpsCount > 0 && spsCount > 0 && ppsCount > 0);

    addByte(0xA0); addByte(0); addByte(1);      /* vps array, numNalus = 1 */
    addByte((vpsCount >> 8) & 0xFF); addByte(vpsCount & 0xFF);
    for (unsigned i = 0; i < vpsCount; i++) addByte(vps[i]);

    addByte(0xA1); addByte(0); addByte(1);      /* sps array, numNalus = 1 */
    addByte((spsCount >> 8) & 0xFF); addByte(spsCount & 0xFF);
    for (unsigned i = 0; i < spsCount; i++) addByte(sps[i]);

    addByte(0xA2); addByte(0); addByte(1);      /* pps array, numNalus = 1 */
    addByte((ppsCount >> 8) & 0xFF); addByte(ppsCount & 0xFF);
    for (unsigned i = 0; i < ppsCount; i++) addByte(pps[i]);

    if (vps) delete[] vps;
    if (sps) delete[] sps;
    if (pps) delete[] pps;
    free(pDup);

    long sz = ftell(m_hFile) - size;
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_mjpa()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("mjpa");

    for (int i = 0; i < 6; i++) addByte(0);
    addByte(0); addByte(1);
    addWord(0); addWord(0); addWord(0);
    addByte((m_szVideo.cx >> 8) & 0xFF); addByte(m_szVideo.cx & 0xFF);
    addByte((m_szVideo.cy >> 8) & 0xFF); addByte(m_szVideo.cy & 0xFF);
    addWord(0x00480000); addWord(0x00480000);
    addWord(0);
    addByte(1);
    for (int i = 0; i < 31; i++) addByte(0);
    addByte(0); addByte(0x18); addByte(0xFF); addByte(0xFF);

    /* fiel + gama 子 box 模板 */
    static const BYTE tmpl[26] = {
        0x00,0x00,0x00,0x0A,'f','i','e','l',0x02,0x01,0x00,0x00,
        0x00,0x0C,'g','a','m','a',0x00,0x01,0xCC,0xCC,0x00,0x00,0x00,0x00
    };
    for (int i = 0; i < 26; i++) addByte(tmpl[i]);

    long sz = ftell(m_hFile) - size;
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_esds()
{
    /* MPEG-4 VOL configuration copied from the original library. */
    static const BYTE tmpl[32] = {
        0x00,0x00,0x01,0xB0,0xF3,0x00,
        0x00,0x01,0xB5,0x0E,0xE0,0x40,0xC0,0xCF,
        0x00,0x00,0x01,0x00,
        0x00,0x00,0x01,0x20,0x00,0x84,0x40,0xFA,
        0x28,0x2F,0xA0,0xF0,0xA2,0x1F
    };
    BYTE buf[32];
    memcpy(buf, tmpl, sizeof(buf));

    CMpeg4BitStream bs;
    bs.Init(buf, sizeof(buf) * 8, 0);
    bs.WriteBit(0xD5, (UINT)m_szVideo.cx, 13);
    bs.WriteBit(0xE3, (UINT)m_szVideo.cy, 13);

    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("esds");
    addWord(0);                             /* version+flags */

    addByte(3);                             /* ES_DescrTag */
    addByte(0x80); addByte(0x80); addByte(0x80);
    long pos1 = ftell(m_hFile);
    addByte(0); addByte(0); addByte(0); addByte(4);
    addByte(0x80); addByte(0x80); addByte(0x80);
    long pos2 = ftell(m_hFile);
    addByte(0); addByte(0x20); addByte(0x11); addByte(0);
    addByte(0xFF); addByte(0xFF);
    addWord(0x000FFFFF); addWord(0x000FFFFF);
    addByte(5);                             /* DecSpecificInfoTag */
    addByte(0x80); addByte(0x80); addByte(0x80);
    addByte(0x20); addByte(0x11);
    for (int i = 0; i < 32; i++) addByte(buf[i]);
    ModifyByte(pos1, (ftell(m_hFile) - pos1) & 0xFF);
    addByte(6);                             /* SLConfigDescrTag */
    addByte(0x80); addByte(0x80); addByte(0x80);
    addByte(1); addByte(2);
    ModifyByte(pos2, (ftell(m_hFile) - pos2) & 0xFF);

    long sz = ftell(m_hFile) - size;
    setWord(size, sz);
    return sz;
}

long CMP4Trak::addAtom_mp4v()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("mp4v");

    for (int i = 0; i < 6; i++) addByte(0);
    addByte(0); addByte(1);
    addWord(0); addWord(0); addWord(0);
    addByte((m_szVideo.cx >> 8) & 0xFF); addByte(m_szVideo.cx & 0xFF);
    addByte((m_szVideo.cy >> 8) & 0xFF); addByte(m_szVideo.cy & 0xFF);
    addWord(0x00480000); addWord(0x00480000);
    addWord(0);
    addByte(1);
    for (int i = 0; i < 31; i++) addByte(0);
    addByte(0); addByte(0x18); addByte(0xFF); addByte(0xFF);
    long sz = 8 + 6 + 2 + 12 + 4 + 8 + 4 + 32 + 4;
    sz += addAtom_esds();

    setWord(size, sz);
    return sz;
}

/* ---------------- 帧写入 ---------------- */

int CMP4Trak::WriteVideoFrame(LPBYTE pFrame, int cbFrame, DWORD32 dwRTPTimeStamp)
{
    if (m_hFile == NULL)
        return -1;
    if (m_pMP4Write == NULL)
        return -1;

    /* 剥掉 AnnexB 起始码: mdat 内用 4 字节长度前缀 */
    if (pFrame[0] == 0 && pFrame[1] == 0 && pFrame[2] == 0 && pFrame[3] == 1) {
        pFrame += 4;
        cbFrame -= 4;
    }

    /* WriteHeader 懒触发(首帧时写 ftyp/JCOX/mdat 头) */
    if (m_pMP4Write->m_bHasWriteFtyp == FALSE)
        m_pMP4Write->WriteHeader();

    BOOL32 bIFrame = IsIFrame(pFrame);
    DWORD32 dwDuration;

    if (m_pMP4Write->m_dwMP4Flags & MP4_FLAGS_JCOK) {
        /* JCOK 模式: 每 sample 前写 8 字节 tagMP4SampleHeader, 每帧一个 chunk */
        if (m_pMP4Write->m_pTrakLastWrite != this) {
            m_pMP4Write->m_pTrakLastWrite = this;
            m_nFirstChunk = m_dwFrameIndex;
        }

        if (m_dwTickRTPLast == 0 || m_dwFrameIndex == 0)
            dwDuration = 3600;              /* 首帧按 25fps */
        else if (dwRTPTimeStamp < m_dwTickRTPLast) {
            DebugTrace("RTP timestamp loop back,m_dwTickRTPLast=%u,dwRTPTimeStamp=%u,dwDurationLastFrame=%u",
                       m_dwTickRTPLast, dwRTPTimeStamp, dwRTPTimeStamp + (DWORD32)0xFFFFFFFF - m_dwTickRTPLast);
            dwDuration = 3600;
        } else {
            dwDuration = dwRTPTimeStamp - m_dwTickRTPLast;
        }
        m_dwTickRTPLast = dwRTPTimeStamp;

        /* Recovery header is private; stco points at the standard NAL length. */
        m_lst_stco.push_back(ftell(m_hFile) + 8);

        tagMP4SampleHeader sh;
        sh.trakid = m_trakid;
        sh.size = cbFrame;
        sh.flags = bIFrame ? 1 : 0;         /* bit0: keyframe */
        sh.duration = dwDuration;
        DWORD32 dwRaw[2];
        dwRaw[0] = ((DWORD32)sh.trakid) | (sh.size << 8);
        dwRaw[1] = ((DWORD32)sh.flags) | (sh.duration << 8);
        if (system_fwrite(dwRaw, 1, 8, m_hFile) != 8) {
            DebugTrace("[%s:%5d] A write error has occured! error ret:%d, len:%d, error=%d %s\n",
                       "src/libmp4.cpp", __LINE__, 8, 8, ferror(m_hFile), strerror(errno));
            return -1;
        }

        DWORD32 dwNalSize = htonl((DWORD32)cbFrame);
        if (system_fwrite(&dwNalSize, 1, 4, m_hFile) != 4)
            return -1;

        if (system_fwrite(pFrame, 1, cbFrame, m_hFile) != (size_t)cbFrame) {
            DebugTrace("[%s:%5d] A write error has occured! error ret:%d, len:%d, error=%d %s\n",
                       "src/libmp4.cpp", __LINE__, 0, cbFrame, ferror(m_hFile), strerror(errno));
            return -1;
        }

        m_lst_stsz.push_back(cbFrame + 4);  /* 含 4 字节(sh 后半) */
        {
            tagMP4Node_stsc *pNode = new tagMP4Node_stsc;
            pNode->FirstChunk = m_dwFrameIndex + 1;
            pNode->SamplesPerChunk = 1;
            pNode->SampleDescriptionID = 1;
            m_lst_stsc.push_back(pNode);
        }
        OnNewDuration(dwDuration);
        if (bIFrame)
            m_lst_stss.push_back(m_lst_stsz.size());

        m_dwFrameIndex++;
        if (m_pMP4Write->m_dwMP4Flags & MP4_FLAGS_AUTO_FFLUSH)
            m_pMP4Write->fflush();
        return 0;
    }

    /* 普通模式: 4 字节大端长度前缀 + 裸数据, 无 sample header */
    if (m_pMP4Write->m_pTrakLastWrite != this) {
        m_pMP4Write->m_pTrakLastWrite = this;
        m_nFirstChunk = m_dwFrameIndex;
    }

    if (m_dwTickRTPLast == 0 || m_dwFrameIndex == 0)
        dwDuration = 3600;
    else if (dwRTPTimeStamp < m_dwTickRTPLast) {
        DebugTrace("RTP timestamp loop back,m_dwTickRTPLast=%u,dwRTPTimeStamp=%u,dwDurationLastFrame=%u",
                   m_dwTickRTPLast, dwRTPTimeStamp, dwRTPTimeStamp + (DWORD32)0xFFFFFFFF - m_dwTickRTPLast);
        dwDuration = 3600;
    } else {
        dwDuration = dwRTPTimeStamp - m_dwTickRTPLast;
    }
    m_dwTickRTPLast = dwRTPTimeStamp;

    m_lst_stco.push_back(ftell(m_hFile));       /* len 字段起点(读端 +4 即数据) */

    DWORD32 dwLen = htonl(cbFrame);
    if (system_fwrite(&dwLen, 1, 4, m_hFile) != 4) {
        DebugTrace("[%s:%5d] A write error has occured! error ret:%d, len:%d, error=%d %s\n",
                   "src/libmp4.cpp", __LINE__, 4, 4, ferror(m_hFile), strerror(errno));
        return -1;
    }

    if (system_fwrite(pFrame, 1, cbFrame, m_hFile) != (size_t)cbFrame) {
        DebugTrace("[%s:%5d] A write error has occured! error ret:%d, len:%d, error=%d %s\n",
                   "src/libmp4.cpp", __LINE__, 0, cbFrame, ferror(m_hFile), strerror(errno));
        return -1;
    }

    m_lst_stsz.push_back(cbFrame + 4);
    {
        tagMP4Node_stsc *pNode = new tagMP4Node_stsc;
        pNode->FirstChunk = m_dwFrameIndex + 1;
        pNode->SamplesPerChunk = 1;
        pNode->SampleDescriptionID = 1;
        m_lst_stsc.push_back(pNode);
    }
    OnNewDuration(dwDuration);
    if (bIFrame)
        m_lst_stss.push_back(m_lst_stsz.size());

    m_dwFrameIndex++;
    if (m_pMP4Write->m_dwMP4Flags & MP4_FLAGS_AUTO_FFLUSH)
        m_pMP4Write->fflush();
    return 0;
}

/* ulaw/amr 帧写入核心(无 RTP 头) */
int CMP4Trak::OnUlawFrameHelper(LPBYTE pFrame, int cbFrame, DWORD32 dwRTPTimeStamp)
{
    m_dwRTPTimeStamp = dwRTPTimeStamp;

    /* JCOK 模式: tagMP4SampleHeader + 数据 */
    if (m_pMP4Write->m_dwMP4Flags & MP4_FLAGS_JCOK) {
        if (m_pMP4Write->m_pTrakLastWrite != this) {
            m_pMP4Write->m_pTrakLastWrite = this;
            m_nFirstChunk = m_dwFrameIndex;
        }

        m_lst_stco.push_back(ftell(m_hFile) + 8);

        tagMP4SampleHeader sh;
        sh.trakid = m_trakid;
        sh.size = cbFrame;
        sh.flags = 1;
        sh.duration = cbFrame;              /* ulaw duration = 字节数(8000Hz) */
        DWORD32 dwRaw[2];
        dwRaw[0] = ((DWORD32)sh.trakid) | (sh.size << 8);
        dwRaw[1] = ((DWORD32)sh.flags) | (sh.duration << 8);
        if (system_fwrite(dwRaw, 1, 8, m_hFile) != 8)
            return -1;

        if (system_fwrite(pFrame, 1, cbFrame, m_hFile) != (size_t)cbFrame)
            return -1;

        m_lst_stsz.push_back(cbFrame);        /* ulaw 定长, 供 stsz uniform 判断 */
        {
            tagMP4Node_stsc *pNode = new tagMP4Node_stsc;
            pNode->FirstChunk = m_stsz_count + 1;
            pNode->SamplesPerChunk = 1;
            pNode->SampleDescriptionID = 1;
            m_lst_stsc.push_back(pNode);
        }
        m_stsz_count++;
        OnNewDuration(cbFrame);
        m_dwFrameIndex++;
        return 0;
    }

    /* 普通模式: 数据直接写, stsc 每 chunk 一样 */
    m_pMP4Write->m_pTrakLastWrite = this;
    m_nFirstChunk = m_dwFrameIndex;
    m_lst_stco.push_back(ftell(m_hFile));

    if (system_fwrite(pFrame, 1, cbFrame, m_hFile) != (size_t)cbFrame)
        return -1;

    m_lst_stsz.push_back(cbFrame);
    {
        tagMP4Node_stsc *pNode = new tagMP4Node_stsc;
        pNode->FirstChunk = m_stsz_count + 1;
        pNode->SamplesPerChunk = 1;
        pNode->SampleDescriptionID = 1;
        m_lst_stsc.push_back(pNode);
    }
    m_stsz_count++;
    OnNewDuration(cbFrame);
    m_dwFrameIndex++;
    return 0;
}

int CMP4Trak::OnUlawFrame(LPBYTE pFrame, int cbFrame, DWORD32 dwRTPTimeStamp)
{
    /* RTP 时间戳回退时插入静音帧补齐 */
    if (m_dwFrameIndex != 0 && m_dwRTPTimeStamp != 0
        && dwRTPTimeStamp > m_dwRTPTimeStamp) {
        int nTimes = (dwRTPTimeStamp - m_dwRTPTimeStamp + cbFrame - 1) / cbFrame;
        if (nTimes >= 2) {
            static BYTE mute[4096];
            memset(mute, 0xFF, sizeof(mute));   /* ulaw 静音 0xFF */
            int i;
            for (i = 0; i < nTimes - 1; i++) {
                static int nInserted = 0;
                nInserted++;
                OnUlawFrameHelper(mute, cbFrame, m_dwRTPTimeStamp + cbFrame * (i + 1));
            }
        }
    }
    return OnUlawFrameHelper(pFrame, cbFrame, dwRTPTimeStamp);
}

int CMP4Trak::OnAmrFrameHelper(LPBYTE pFrame, int cbFrame, DWORD32 dwRTPTimeStamp)
{
    if (pFrame == NULL || cbFrame <= 0)
        return -1;

    BYTE ft = (BYTE)((pFrame[0] >> 3) & 0x0F);

    if (ft >= COUNT_OF(m_amr_packed_size))
        return -1;

    if (m_amr_ft != 0 && m_amr_ft != ft) {
        ASSERT(m_amr_ft == 0 || m_amr_ft == ft);
    }
    ASSERT(cbFrame == m_amr_packed_size[ft] + 1);

    m_dwRTPTimeStamp = dwRTPTimeStamp;

    if (m_pMP4Write->m_dwMP4Flags & MP4_FLAGS_JCOK) {
        if (m_pMP4Write->m_pTrakLastWrite != this) {
            m_pMP4Write->m_pTrakLastWrite = this;
            m_nFirstChunk = m_dwFrameIndex;
        }

        m_lst_stco.push_back(ftell(m_hFile) + 8);

        tagMP4SampleHeader sh;
        sh.trakid = m_trakid;
        sh.size = cbFrame;
        sh.flags = 1;
        sh.duration = 160;                  /* amr 20ms */
        DWORD32 dwRaw[2];
        dwRaw[0] = ((DWORD32)sh.trakid) | (sh.size << 8);
        dwRaw[1] = ((DWORD32)sh.flags) | (sh.duration << 8);
        if (system_fwrite(dwRaw, 1, 8, m_hFile) != 8)
            return -1;

        if (system_fwrite(pFrame, 1, cbFrame, m_hFile) != (size_t)cbFrame)
            return -1;

        if (m_lst_stsz.empty())
            m_lst_stsz.push_back(cbFrame);

        {
            tagMP4Node_stsc *pNode = new tagMP4Node_stsc;
            pNode->FirstChunk = m_stsz_count + 1;
            pNode->SamplesPerChunk = 1;
            pNode->SampleDescriptionID = 1;
            m_lst_stsc.push_back(pNode);
        }
        m_stsz_count++;
        OnNewDuration(160);
        m_dwFrameIndex++;
        return 0;
    }

    m_pMP4Write->m_pTrakLastWrite = this;
    m_lst_stco.push_back(ftell(m_hFile));
    if (system_fwrite(pFrame, 1, cbFrame, m_hFile) != (size_t)cbFrame)
        return -1;

    if (m_lst_stsz.empty())
        m_lst_stsz.push_back(cbFrame);

    {
        tagMP4Node_stsc *pNode = new tagMP4Node_stsc;
        pNode->FirstChunk = m_stsz_count + 1;
        pNode->SamplesPerChunk = 1;
        pNode->SampleDescriptionID = 1;
        m_lst_stsc.push_back(pNode);
    }
    m_stsz_count++;
    OnNewDuration(160);
    m_dwFrameIndex++;
    return 0;
}

int CMP4Trak::OnAmrFrame(LPBYTE pFrame, int cbFrame, DWORD32 dwRTPTimeStamp)
{
    if (pFrame == NULL || cbFrame < 2)
        return -1;

    /* RFC 4867 octet-aligned payload: CMR, one or more TOCs, then speech data. */
    int frameCount = 1;
    while (frameCount < cbFrame && (pFrame[frameCount] & 0x80) != 0)
        frameCount++;

    if (frameCount >= cbFrame)
        return -1;

    BYTE ft = (BYTE)((pFrame[frameCount] >> 3) & 0x0F);
    if (ft >= COUNT_OF(m_amr_packed_size))
        return -1;

    int packedSize = m_amr_packed_size[ft];
    if (cbFrame != 1 + frameCount * (packedSize + 1))
        return -1;

    LPBYTE payload = pFrame + frameCount + 1;
    DWORD32 timestamp = m_dwRTPTimeStamp;
    for (int i = 0; i < frameCount; i++) {
        BYTE frame[32];
        frame[0] = pFrame[i + 1];
        memcpy(frame + 1, payload, packedSize);
        timestamp += 160;
        int ret = OnAmrFrameHelper(frame, packedSize + 1, timestamp);
        if (ret != 0)
            return ret;
        payload += packedSize;
    }
    (void)dwRTPTimeStamp; /* 原实现按上一帧时间戳连续展开聚合包。 */
    return 0;
}

int CMP4Trak::WriteAudioFrameHelper(LPBYTE pFrame, int cbFrame,
                                    DWORD32 dwRTPTimeStamp, BOOL32 bRTPHeader)
{
    if ((m_type & ~8) == 0) {               /* ulaw/alaw (0/8) */
        if (bRTPHeader) {
            /* 剥 RTP 头(12 字节) */
            pFrame += 12;
            cbFrame -= 12;
        }
        return OnUlawFrame(pFrame, cbFrame, dwRTPTimeStamp);
    }
    return OnAmrFrame(pFrame, cbFrame, dwRTPTimeStamp);
}

int CMP4Trak::WriteAudioFrame(LPBYTE pFrame, int cbFrame, DWORD32 dwRTPTimeStamp)
{
    if ((m_type & ~8) != 0 && m_dwRTPTimeStamp != 0)
        dwRTPTimeStamp += m_dwRTPTimeStamp;

    return WriteAudioFrameHelper(pFrame, cbFrame, dwRTPTimeStamp, TRUE);
}

int CMP4Trak::WriteAudioFrameEx(LPBYTE pFrame, int cbFrame, DWORD32 dwRTPTimeStamp)
{
    return WriteAudioFrameHelper(pFrame, cbFrame, dwRTPTimeStamp, FALSE);
}

/* ------------------------------------------------------------------ */
/* CMP4Write                                                           */
/* ------------------------------------------------------------------ */

CMP4Write::CMP4Write()
{
    m_bHasWriteFtyp = FALSE;
    m_pos_mdat = 0;
    m_pos_jcok = 0;
    m_pos_moov = 0;
    m_pTrakLastWrite = NULL;
    m_dwTickStartRecord = 0;
    m_dwFlags = 0;
    m_dwMP4Flags = 0;
}

CMP4Write::~CMP4Write()
{
    if (m_hFile) {
        fclose(m_hFile);
        m_hFile = NULL;
    }
    Empty();
}

int CMP4Write::fflush()
{
    if (m_hFile == NULL)
        return -1;
    int ret = ::fflush(m_hFile);
    sync();
    return ret;
}

int CMP4Write::Attach(FILE *hFile)
{
    if (m_hFile != NULL)
        return -1;
    m_hFile = hFile;
    m_dwFlags |= MP4F_ATTACH;
    return 0;
}

void CMP4Write::Detach()
{
    m_hFile = NULL;
    m_dwFlags = 0;
}

int CMP4Write::Open(const char *pszFile, DWORD32 dwFlags)
{
    ASSERT(!m_hFile);
    if (m_hFile)
        return -1;
    if (pszFile == NULL || pszFile[0] == '\0')
        return -1;

    m_hFile = fopen(pszFile, "wb");
    if (dwFlags & MP4_FLAGS_AUTO_FFLUSH)
        dwFlags |= MP4_FLAGS_JCOK;
    m_dwMP4Flags = dwFlags;

    fprintf(stdout, "\033[m[-DBG-] [%s:%5d] ~m_hFile:%p, fd:%d\n",
            "src/libmp4.cpp", 2576, m_hFile, m_hFile ? fileno(m_hFile) : -1);

    return (m_hFile == NULL) ? -1 : 0;
}

void CMP4Write::Empty()
{
    for (unsigned i = 0; i < m_arrTrak.size(); i++)
        delete m_arrTrak[i];
    m_arrTrak.clear();
}

int CMP4Write::WriteHeader()
{
    if (m_bHasWriteFtyp)
        return 0;

    struct timeval tv;
    gettimeofday(&tv);

    addAtom_ftyp();

    if (m_dwMP4Flags & MP4_FLAGS_JCOK) {
        m_pos_jcok = ftell(m_hFile);
        addAtom_JCOK();
    }

    m_pos_mdat = ftell(m_hFile);
    addWord(0);                             /* mdat size 占位 */
    add4ByteString("mdat");
    m_bHasWriteFtyp = TRUE;
    fflush();
    return 0;
}

long CMP4Write::addAtom_ftyp()
{
    long size = ftell(m_hFile);
    if (m_dwFlags & MP4F_ULAW) {            /* 3gp 音频 */
        addWord(0);
        add4ByteString("ftyp");
        add4ByteString("3gp5");
        addWord(0);                         /* minor version */
        add4ByteString("3gp5");
        add4ByteString("isom");
        setWord(size, 24);
        return 24;
    }
    addWord(0);
    add4ByteString("ftyp");
    add4ByteString("mp42");
    addWord(0);
    add4ByteString("mp42");
    add4ByteString("isom");
    add4ByteString("qt  ");
    setWord(size, 28);
    return 28;
}

long CMP4Write::addAtom_JCOK()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("JCOX");                 /* Close 时改成 JCOK */
    addWord(1);                             /* version */
    addWord(m_arrTrak.size());

    for (unsigned i = 0; i < m_arrTrak.size(); i++) {
        CMP4Trak *pTrak = m_arrTrak[i];
        addWord(pTrak->m_trakid);
        add4ByteString(pTrak->m_handlerType);
        if (pTrak->IsVideoTrak()) {
            add4ByteString(pTrak->m_bH265 ? "H265" : "H264");
            addWord(pTrak->m_szVideo.cx);
            addWord(pTrak->m_szVideo.cy);
            addWord(pTrak->m_timescale);
            if (pTrak->m_fmtp_spropparametersets) {
                addWord(strlen(pTrak->m_fmtp_spropparametersets));
                addArbitraryString(pTrak->m_fmtp_spropparametersets, FALSE);
            } else {
                addWord(0);
            }
        } else {
            add4ByteString("ULAW");
        }
    }

    long sz = ftell(m_hFile) - size;
    setWord(size, sz);
    return sz;
}

long CMP4Write::addAtom_moov()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("moov");
    long sz = addAtom_mvhd();

    for (unsigned i = 0; i < m_arrTrak.size(); i++) {
        CMP4Trak *pTrak = m_arrTrak[i];
        if (pTrak->IsAudioTrak()) {
            if (pTrak->m_stsz_count == 0)
                continue;
        } else {
            if (pTrak->m_lst_stsz.size() == 0)
                continue;
        }
        sz += pTrak->addAtom_trak();
    }

    sz = 8 + sz;
    sz = ftell(m_hFile) - size;             /* 以实际落盘为准 */
    setWord(size, sz);
    return sz;
}

long CMP4Write::addAtom_mvhd()
{
    long size = ftell(m_hFile);
    addWord(0);
    add4ByteString("mvhd");
    addWord(0);                             /* version+flags */

    struct timeval tv;
    gettimeofday(&tv);
    unsigned s = (unsigned)tv.tv_sec + 0x7C254000;
    addWord(s);                             /* creation */
    addWord(s);                             /* modification */

    /* duration @600Hz: 优先 video */
    DWORD32 dwDuration = 600;
    CMP4Trak *pVideoTrak = FindVideoTrak();
    CMP4Trak *pAudioTrak = FindAudioTrak();
    CMP4Trak *p = NULL;
    if (pVideoTrak && pVideoTrak->m_lst_stsz.size() > 0)
        p = pVideoTrak;
    else if (pAudioTrak && pAudioTrak->m_stsz_count > 0)
        p = pAudioTrak;
    if (p) {
        double d = (double)p->m_duration / ((double)p->m_timescale / 600.0);
        dwDuration = (DWORD32)d;
    }

    addWord(600);                           /* timescale */
    addWord(dwDuration);
    addWord(0x00010000);                    /* rate 1.0 */
    addWord(0x00000100);                    /* volume 1.0 */
    addWord(0);
    addWord(0);
    addWord(0x00010000); addWord(0); addWord(0);
    addWord(0); addWord(0x00010000); addWord(0);
    addWord(0); addWord(0); addWord(0x40000000);
    for (int i = 0; i < 6; i++) addWord(0);
    addWord(0x7D9);                         /* next track id 2009 */

    setWord(size, 0x6C);
    return 0x6C;
}

CMP4Trak *CMP4Write::FindVideoTrak()
{
    for (unsigned i = 0; i < m_arrTrak.size(); i++) {
        if (strncmp(m_arrTrak[i]->m_handlerType, "vide", 4) == 0)
            return m_arrTrak[i];
    }
    return NULL;
}

CMP4Trak *CMP4Write::FindAudioTrak()
{
    for (unsigned i = 0; i < m_arrTrak.size(); i++) {
        if (strncmp(m_arrTrak[i]->m_handlerType, "soun", 4) == 0)
            return m_arrTrak[i];
    }
    return NULL;
}

int CMP4Write::Close()
{
    ASSERT(!IsRepairMode());

    if (m_hFile != NULL) {
        fflush();
        if (m_pos_mdat != 0) {
            fprintf(stdout, "\033[m[-DBG-] [%s:%5d] ~m_hFile:%p\n",
                    "src/libmp4.cpp", 2623, m_hFile);

            long pos = ftell(m_hFile);
            setWord(m_pos_mdat, pos - m_pos_mdat);

            for (unsigned i = 0; i < m_arrTrak.size(); i++)
                m_arrTrak[i]->PreClose();

            addAtom_moov();

            if ((m_dwMP4Flags & MP4_FLAGS_JCOK) && m_pos_jcok != 0) {
                long posSave = ftell(m_hFile);
                fseek(m_hFile, m_pos_jcok + 4, SEEK_SET);
                system_fwrite("JCOK", 1, 4, m_hFile);
                fseek(m_hFile, posSave, SEEK_SET);
                fflush();
            }
        }
        fclose(m_hFile);
    }

    m_hFile = NULL;
    m_dwFlags = 0;
    m_bHasWriteFtyp = FALSE;
    m_pTrakLastWrite = NULL;
    m_dwTickStartRecord = 0;
    m_pos_mdat = 0;
    m_pos_jcok = 0;

    Empty();
    return 0;
}

int CMP4Write::Repair()
{
    if (m_hFile == NULL || !(m_dwFlags & MP4F_ATTACH)) {
        ASSERT(FALSE);
        return -1;
    }
    if (m_pos_mdat == 0)
        return 0;

    long pos = ftell(m_hFile);
    setWord(m_pos_mdat, pos - m_pos_mdat);

    if (m_pos_moov != 0)
        fseek(m_hFile, m_pos_moov, SEEK_SET);

    long cur = ftell(m_hFile);
    ftruncate(fileno(m_hFile), cur);

    addAtom_moov();

    if (m_pos_jcok != 0) {
        fseek(m_hFile, m_pos_jcok + 4, SEEK_SET);
        system_fwrite("JCOR", 1, 4, m_hFile);
        fflush();
    }
    return 0;
}

BOOL32 CMP4Write::GetFileSize(LONGLONG *lpFileSize)
{
    long pos = ftell(m_hFile);
    fseek(m_hFile, 0, SEEK_END);
    long size = ftell(m_hFile);
    fseek(m_hFile, pos, SEEK_SET);
    *lpFileSize = size;
    return TRUE;
}

DWORD32 CMP4Write::GetRecordTick()
{
    if (m_dwTickStartRecord == 0)
        return 0;
    time_t t;
    time(&t);
    return (DWORD32)(t - m_dwTickStartRecord);
}

int CMP4Write::InitVideo(DWORD32 dwType, CSize szVideo, const char *sprop_parameter_sets)
{
    if (dwType > 0x60)
        dwType = 0x60;                      /* clamp rtp payload type */

    if (FindVideoTrak() != NULL) {
        ASSERT(FALSE);
        return 0;
    }
    if (m_hFile == NULL) {
        ASSERT(m_hFile);
        return -1;
    }

    CMP4Trak *pTrak = new CMP4Trak;
    pTrak->m_pMP4Write = this;
    pTrak->m_hFile = m_hFile;
    pTrak->InitVideoTrakInfo(dwType, "vide", szVideo, sprop_parameter_sets, 90000);
    m_arrTrak.push_back(pTrak);
    return 0;
}

int CMP4Write::InitAudio(DWORD32 dwType)
{
    if (FindAudioTrak() != NULL) {
        ASSERT(FALSE);
        return 0;
    }
    if (m_hFile == NULL) {
        ASSERT(m_hFile);
        return -1;
    }

    CMP4Trak *pTrak = new CMP4Trak;
    pTrak->m_pMP4Write = this;
    pTrak->m_hFile = m_hFile;
    pTrak->InitAudioTrakInfo(dwType, "soun", 8000);
    m_arrTrak.push_back(pTrak);

    if (dwType == 0)                        /* RTP_TYPE_ULAW */
        m_dwFlags |= MP4F_ULAW;
    return 0;
}

int CMP4Write::WriteVideoFrame(LPBYTE pFrame, int cbFrame, DWORD32 dwRTPTimeStamp)
{
    if (m_hFile == NULL)
        return -1;
    if (m_bHasWriteFtyp == FALSE)
        WriteHeader();

    CMP4Trak *pTrak = FindVideoTrak();
    if (pTrak == NULL)
        return -1;
    return pTrak->WriteVideoFrame(pFrame, cbFrame, dwRTPTimeStamp);
}

int CMP4Write::WriteAudioFrame(LPBYTE pFrame, int cbFrame, DWORD32 dwRTPTimeStamp)
{
    if (m_hFile == NULL)
        return -1;
    if (m_bHasWriteFtyp == FALSE)
        WriteHeader();

    CMP4Trak *pTrak = FindAudioTrak();
    if (pTrak == NULL)
        return -1;
    return pTrak->WriteAudioFrame(pFrame, cbFrame, dwRTPTimeStamp);
}

int CMP4Write::WriteAudioFrameEx(LPBYTE pFrame, int cbFrame, DWORD32 dwRTPTimeStamp)
{
    if (m_hFile == NULL)
        return -1;
    if (m_bHasWriteFtyp == FALSE)
        WriteHeader();

    CMP4Trak *pTrak = FindAudioTrak();
    if (pTrak == NULL)
        return -1;
    return pTrak->WriteAudioFrameEx(pFrame, cbFrame, dwRTPTimeStamp);
}

int CMP4Write::WriteAudioFrameHelper(LPBYTE pFrame, int cbFrame,
                                     DWORD32 dwRTPTimeStamp, BOOL32 bRTPHeader)
{
    if (m_hFile == NULL)
        return -1;
    if (m_bHasWriteFtyp == FALSE)
        WriteHeader();

    CMP4Trak *pTrak = FindAudioTrak();
    if (pTrak == NULL)
        return 0;
    return pTrak->WriteAudioFrameHelper(pFrame, cbFrame, dwRTPTimeStamp, bRTPHeader);
}

int CMP4Write::WriteFrame(BOOL32 bVideo, LPBYTE pFrame, int cbFrame, DWORD32 dwRTPTimeStamp)
{
    int ret;
    if (bVideo)
        ret = WriteVideoFrame(pFrame, cbFrame, dwRTPTimeStamp);
    else
        ret = WriteAudioFrameHelper(pFrame, cbFrame, dwRTPTimeStamp, TRUE);
    if (ret == 0 && (m_dwMP4Flags & MP4_FLAGS_AUTO_FFLUSH))
        fflush();
    return ret;
}

int CMP4Write::WriteFrameEx(BOOL32 bVideo, LPBYTE pFrame, int cbFrame, DWORD32 dwRTPTimeStamp)
{
    int ret;
    if (bVideo)
        ret = WriteVideoFrame(pFrame, cbFrame, dwRTPTimeStamp);
    else
        ret = WriteAudioFrameEx(pFrame, cbFrame, dwRTPTimeStamp);
    if (ret == 0 && (m_dwMP4Flags & MP4_FLAGS_AUTO_FFLUSH))
        fflush();
    return ret;
}

/* ------------------------------------------------------------------ */
/* CMP4Read_atom                                                       */
/* ------------------------------------------------------------------ */

CMP4Read_atom::CMP4Read_atom()
{
    m_start = 0;
    m_end = 0;
    m_size = 0;
    memset(m_type, 0, sizeof(m_type));
    m_hFile = NULL;
    m_bHasChildAtom = FALSE;
    m_depth = 0;
}

CMP4Read_atom::~CMP4Read_atom()
{
    for (unsigned i = 0; i < m_arrChildAtom.size(); i++)
        delete m_arrChildAtom[i];
    m_arrChildAtom.clear();
}

CMP4Read_atom *CMP4Read_atom::CreateAtom(const char *type)
{
    CMP4Read_atom *pAtom = NULL;

    if (type == NULL) {
        pAtom = new CMP4Read_atom;
    }
    else if (strcmp(type, "trak") == 0)     pAtom = new CMP4Read_atom_trak;
    else if (strcmp(type, "tkhd") == 0)     pAtom = new CMP4Read_atom_tkhd;
    else if (strcmp(type, "hdlr") == 0)     pAtom = new CMP4Read_atom_hdlr;
    else if (strcmp(type, "mdhd") == 0)     pAtom = new CMP4Read_atom_mdhd;
    else if (strcmp(type, "stsd") == 0)     pAtom = new CMP4Read_atom_stsd;
    else if (strcmp(type, "avc1") == 0)     pAtom = new CMP4Read_atom_avc1;
    else if (strcmp(type, "avcC") == 0)     pAtom = new CMP4Read_atom_avcC;
    else if (strcmp(type, "hvc1") == 0)     pAtom = new CMP4Read_atom_hvc1;
    else if (strcmp(type, "hvcC") == 0)     pAtom = new CMP4Read_atom_hvcC;
    else if (strcmp(type, "mp4v") == 0)     pAtom = new CMP4Read_atom_mp4v;
    else if (strcmp(type, "stts") == 0)     pAtom = new CMP4Read_atom_stts;
    else if (strcmp(type, "stsc") == 0)     pAtom = new CMP4Read_atom_stsc;
    else if (strcmp(type, "stsz") == 0)     pAtom = new CMP4Read_atom_stsz;
    else if (strcmp(type, "stco") == 0)     pAtom = new CMP4Read_atom_stco;
    else if (strcmp(type, "stss") == 0)     pAtom = new CMP4Read_atom_stss;
    else                                    pAtom = new CMP4Read_atom;

    if (type != NULL)
        strncpy(pAtom->m_type, type, 4);

    if (strcmp(pAtom->m_type, "moov") == 0 || strcmp(pAtom->m_type, "trak") == 0
     || strcmp(pAtom->m_type, "mdia") == 0 || strcmp(pAtom->m_type, "minf") == 0
     || strcmp(pAtom->m_type, "stbl") == 0 || strcmp(pAtom->m_type, "stsd") == 0
     || strcmp(pAtom->m_type, "mp4v") == 0 || strcmp(pAtom->m_type, "avc1") == 0
     || strcmp(pAtom->m_type, "hvc1") == 0)
        pAtom->m_bHasChildAtom = TRUE;

    return pAtom;
}

void CMP4Read_atom::Read()
{
    if (!m_bHasChildAtom)
        return;

    while (1) {
        long pos = m_hFile->ftell();
        if (pos >= (long)m_end)
            break;

        BYTE buf[9];
        if (m_hFile->fread(buf, 1, 8) != 8)
            break;

        buf[8] = 0;
        DWORD32 dwSize = ntohl(*(DWORD32 *)buf);

        char szType[5];
        szType[0] = buf[4]; szType[1] = buf[5];
        szType[2] = buf[6]; szType[3] = buf[7];
        szType[4] = 0;

        CMP4Read_atom *pAtom = CreateAtom(szType);
        ASSERT(pAtom);
        if (pAtom == NULL)
            break;

        pAtom->SetFile(m_hFile);
        pAtom->SetStart(pos);
        pAtom->SetSize(dwSize);
        pAtom->SetEnd(pos + dwSize);
        pAtom->Read();

        m_hFile->fseek(pos + dwSize, SEEK_SET);
        m_arrChildAtom.push_back(pAtom);

        if (dwSize == 0)
            break;
    }
}

void CMP4Read_atom::Dump()
{
}

CMP4Read_atom *CMP4Read_atom::FindChildAtom(const char *type)
{
    return FindChildAtomHelper(type, 0);
}

CMP4Read_atom *CMP4Read_atom::FindChildAtomHelper(const char *type, int nIndex)
{
    /* type 形如 "mdia.minf.stbl.stts" 或 "trak[1]", 按层查找, [N] 选第 N 个同名 child */
    char szType[128];
    strncpy(szType, type, sizeof(szType) - 1);
    szType[sizeof(szType) - 1] = 0;

    char *pszSub = strstr(szType, ".");
    if (pszSub)
        *pszSub++ = 0;

    /* 解析尾部 [N] 索引 */
    int nWant = 0;
    char *pszIdx = strrchr(szType, '[');
    if (pszIdx && strchr(pszIdx, ']')) {
        nWant = atoi(pszIdx + 1);
        *pszIdx = 0;
    }

    int nMatch = 0;
    for (unsigned i = 0; i < m_arrChildAtom.size(); i++) {
        CMP4Read_atom *pAtom = m_arrChildAtom[i];
        if (strncmp(pAtom->m_type, szType, 4) != 0)
            continue;

        if (pszSub == NULL) {
            if (nMatch == nWant + nIndex)
                return pAtom;
            nMatch++;
        } else {
            CMP4Read_atom *pChild = pAtom->FindChildAtomHelper(pszSub, nIndex);
            if (pChild)
                return pChild;
        }
    }
    return NULL;
}

/* ---------------- 各 leaf atom 的 Read ---------------- */

void CMP4Read_atom_tkhd::Read()
{
    /* version/flags(4) + create(4) + modify(4) + trackid(4) + reserved(4)
     * + duration(4) ... + width/height 16.16 在 box 尾部 */
    m_hFile->fseek(m_start + 8 + 4 + 4 + 4 + 4 + 4 + 4, SEEK_SET);
    BYTE buf[4];
    m_hFile->fread(buf, 1, 4);
    m_duration = ntohl(*(DWORD32 *)buf);

    m_hFile->fseek(m_start + m_size - 8, SEEK_SET);
    m_hFile->fread(buf, 1, 4);
    m_width = ntohl(*(DWORD32 *)buf) >> 16;
    m_hFile->fread(buf, 1, 4);
    m_height = ntohl(*(DWORD32 *)buf) >> 16;
}

void CMP4Read_atom_mdhd::Read()
{
    m_hFile->fseek(m_start + 8 + 4 + 4 + 4, SEEK_SET);
    BYTE buf[4];
    m_hFile->fread(buf, 1, 4);
    m_timescale = ntohl(*(DWORD32 *)buf);
    m_hFile->fread(buf, 1, 4);
    m_duration = ntohl(*(DWORD32 *)buf);
}

void CMP4Read_atom_hdlr::Read()
{
    m_hFile->fseek(m_start + 8 + 4, SEEK_SET);
    /* version/flags(4) 后可能 4 字节 pre_defined, 再 handler_type */
    BYTE buf[4];
    m_hFile->fread(buf, 1, 4);              /* pre_defined / component type */
    m_hFile->fread(buf, 1, 4);
    memcpy(m_handlerType, buf, 4);
    m_handlerType[4] = 0;
}

void CMP4Read_atom_stsd::Read()
{
    /* 容器: entry_count 后是 sample entry(avc1/hvc1/mp4v/samr/ulaw) */
    m_hFile->fseek(m_start + 8, SEEK_SET);
    BYTE buf[8];
    if (m_hFile->fread(buf, 1, 8) != 8)     /* version+flags + entry_count */
        return;

    long pos = m_start + 16;
    while (pos < (long)m_end) {
        m_hFile->fseek(pos, SEEK_SET);
        if (m_hFile->fread(buf, 1, 8) != 8)
            break;
        DWORD32 dwSize = ntohl(*(DWORD32 *)buf);
        if (dwSize < 8)
            break;

        char szType[5];
        szType[0] = buf[4]; szType[1] = buf[5];
        szType[2] = buf[6]; szType[3] = buf[7];
        szType[4] = 0;

        CMP4Read_atom *pAtom = CreateAtom(szType);
        pAtom->SetFile(m_hFile);
        pAtom->SetStart(pos);
        pAtom->SetSize(dwSize);
        pAtom->SetEnd(pos + dwSize);
        pAtom->Read();
        m_arrChildAtom.push_back(pAtom);

        if (dwSize == 0)
            break;
        pos += dwSize;
    }
}

void CMP4Read_atom_avc1::Read()
{
    /* 在 avc1 尾部扫描定位 avcC 子 box(位置随写侧布局浮动) */
    DWORD32 dwOff = 0;
    m_hFile->fseek(m_start + 70, SEEK_SET);
    BYTE probe[64];
    size_t cb = m_hFile->fread(probe, 1, sizeof(probe));
    for (size_t i = 0; i + 8 <= cb; i++) {
        if (probe[i+4]=='a' && probe[i+5]=='v' && probe[i+6]=='c' && probe[i+7]=='C') {
            dwOff = 70 + (DWORD32)i;
            break;
        }
    }
    if (dwOff == 0)
        return;

    m_hFile->fseek(m_start + dwOff, SEEK_SET);
    BYTE buf[8];
    if (m_hFile->fread(buf, 1, 8) != 8)
        return;
    DWORD32 dwSize = ntohl(*(DWORD32 *)buf);
    if (strncmp((char *)&buf[4], "avcC", 4) != 0)
        return;

    CMP4Read_atom *pAtom = CreateAtom("avcC");
    pAtom->SetFile(m_hFile);
    pAtom->SetStart(m_start + dwOff);
    pAtom->SetSize(dwSize);
    pAtom->SetEnd(m_start + dwOff + dwSize);
    pAtom->Read();
    m_arrChildAtom.push_back(pAtom);
}

void CMP4Read_atom_hvc1::Read()
{
    /* 在 hvc1 尾部扫描定位 hvcC 子 box */
    DWORD32 dwOff = 0;
    m_hFile->fseek(m_start + 70, SEEK_SET);
    BYTE probe[64];
    size_t cb = m_hFile->fread(probe, 1, sizeof(probe));
    for (size_t i = 0; i + 8 <= cb; i++) {
        if (probe[i+4]=='h' && probe[i+5]=='v' && probe[i+6]=='c' && probe[i+7]=='C') {
            dwOff = 70 + (DWORD32)i;
            break;
        }
    }
    if (dwOff == 0)
        return;

    m_hFile->fseek(m_start + dwOff, SEEK_SET);
    BYTE buf[8];
    if (m_hFile->fread(buf, 1, 8) != 8)
        return;
    DWORD32 dwSize = ntohl(*(DWORD32 *)buf);
    if (strncmp((char *)&buf[4], "hvcC", 4) != 0)
        return;

    CMP4Read_atom *pAtom = CreateAtom("hvcC");
    pAtom->SetFile(m_hFile);
    pAtom->SetStart(m_start + dwOff);
    pAtom->SetSize(dwSize);
    pAtom->SetEnd(m_start + dwOff + dwSize);
    pAtom->Read();
    m_arrChildAtom.push_back(pAtom);
}

void CMP4Read_atom_avcC::Empty()
{
    if (m_sps) { delete[] m_sps; m_sps = NULL; }
    if (m_pps) { delete[] m_pps; m_pps = NULL; }
    m_sps_count = 0;
    m_pps_count = 0;
}

void CMP4Read_atom_avcC::Read()
{
    /* avcC: ver(1) profile(1) compat(1) level(1) reserved+lengthSize(1)
     *       reserved+numSPS(1) [len(2) sps...] numPPS(1) [len(2) pps...] */
    m_hFile->fseek(m_start + 8, SEEK_SET);
    BYTE head[8];
    if (m_hFile->fread(head, 1, 6) != 6)
        return;

    int nSPS = head[5] & 0x1F;
    if (nSPS < 1)
        return;

    BYTE len[2];
    m_hFile->fread(len, 1, 2);
    int cbSps = (len[0] << 8) | len[1];
    if (cbSps <= 0 || cbSps > 512)
        return;

    m_sps = new BYTE[cbSps + 1];
    m_sps_count = m_hFile->fread(m_sps, 1, cbSps);

    BYTE nPPS = 0;
    m_hFile->fread(&nPPS, 1, 1);
    if (nPPS >= 1) {
        m_hFile->fread(len, 1, 2);
        int cbPps = (len[0] << 8) | len[1];
        (void)nPPS;
        if (cbPps > 0 && cbPps <= 512) {
            m_pps = new BYTE[cbPps + 1];
            m_pps_count = m_hFile->fread(m_pps, 1, cbPps);
        }
    }
}

void CMP4Read_atom_hvcC::Empty()
{
    if (m_sps) { delete[] m_sps; m_sps = NULL; }
    if (m_pps) { delete[] m_pps; m_pps = NULL; }
    if (m_vps) { delete[] m_vps; m_vps = NULL; }
    m_sps_count = m_pps_count = m_vps_count = 0;
}

void CMP4Read_atom_hvcC::Read()
{
    /* HEVCDecoderConfigurationRecord: 22-byte fields, numOfArrays, arrays. */
    m_hFile->fseek(m_start + 8 + 22, SEEK_SET);
    BYTE numArrays = 0;
    if (m_hFile->fread(&numArrays, 1, 1) != 1)
        return;

    for (int nArray = 0; nArray < numArrays; nArray++) {
        BYTE hdr[3];
        if (m_hFile->fread(hdr, 1, 3) != 3)
            return;
        int nNalus = (hdr[1] << 8) | hdr[2];

        for (int i = 0; i < nNalus; i++) {
            BYTE len[2];
            if (m_hFile->fread(len, 1, 2) != 2)
                return;
            int cb = (len[0] << 8) | len[1];
            if (cb <= 0 || cb > 512)
                return;

            BYTE nalType = hdr[0] & 0x3F;
            BYTE *dst;
            int *pCount;
            if (nalType == 32)      { dst = m_vps ? m_vps : (m_vps = new BYTE[cb + 1], m_vps); pCount = &m_vps_count; }
            else if (nalType == 33) { dst = m_sps ? m_sps : (m_sps = new BYTE[cb + 1], m_sps); pCount = &m_sps_count; }
            else if (nalType == 34) { dst = m_pps ? m_pps : (m_pps = new BYTE[cb + 1], m_pps); pCount = &m_pps_count; }
            else                    { m_hFile->fseek(cb, SEEK_CUR); continue; }

            if (*pCount == 0)
                *pCount = m_hFile->fread(dst, 1, cb);
            else
                m_hFile->fseek(cb, SEEK_CUR);
        }
    }
}

void CMP4Read_atom_mp4v::Read()
{
    m_hFile->fseek(m_start + 8 + 8 + 8 + 8, SEEK_SET);   /* 跳到宽高 */
    BYTE buf[4];
    m_hFile->fread(buf, 1, 2);
    m_width = (buf[0] << 8) | buf[1];
    m_hFile->fread(buf, 1, 2);
    m_height = (buf[0] << 8) | buf[1];
}

void CMP4Read_atom_stts::Read()
{
    /* hdr(8) + version/flags(4) + count(4) + entries */
    m_hFile->fseek(m_start + 12, SEEK_SET);
    BYTE buf[4];
    if (m_hFile->fread(buf, 1, 4) != 4)
        return;
    DWORD32 dwCount = ntohl(*(DWORD32 *)(buf + 0));
    if (dwCount == 0 || dwCount > 0xFE01) {
        if (dwCount)
            dwCount = (DWORD32)-1;
        m_stts = NULL;
        m_stts_count = 0;
        return;
    }

    m_stts = new tagMP4Node_stts[dwCount];
    for (DWORD32 i = 0; i < dwCount; i++) {
        BYTE node[8];
        if (m_hFile->fread(node, 1, 8) != 8)
            break;
        m_stts[i].SampleCount = ntohl(*(DWORD32 *)(node + 0));
        m_stts[i].SampleDuration = ntohl(*(DWORD32 *)(node + 4));
    }
    m_stts_count = dwCount;
}

void CMP4Read_atom_stsc::Read()
{
    /* hdr(8) + version/flags(4) + count(4) + entries */
    m_hFile->fseek(m_start + 12, SEEK_SET);
    BYTE buf[4];
    if (m_hFile->fread(buf, 1, 4) != 4)
        return;
    DWORD32 dwCount = ntohl(*(DWORD32 *)(buf + 0));
    if (dwCount == 0 || dwCount > 0x0AA1) {
        m_stsc = NULL;
        m_stsc_count = 0;
        return;
    }

    m_stsc = new tagMP4Node_stsc[dwCount];
    for (DWORD32 i = 0; i < dwCount; i++) {
        BYTE node[12];
        if (m_hFile->fread(node, 1, 12) != 12)
            break;
        m_stsc[i].FirstChunk = ntohl(*(DWORD32 *)(node + 0));
        m_stsc[i].SamplesPerChunk = ntohl(*(DWORD32 *)(node + 4));
        m_stsc[i].SampleDescriptionID = ntohl(*(DWORD32 *)(node + 8));
    }
    m_stsc_count = dwCount;
}

void CMP4Read_atom_stsz::Read()
{
    /* stsz: hdr(8) + version/flags(4) + sample_size(4) + count(4) [+ table] */
    m_hFile->fseek(m_start + 12, SEEK_SET);
    BYTE buf[8];
    if (m_hFile->fread(buf, 1, 8) != 8)
        return;
    m_size = ntohl(*(DWORD32 *)(buf + 0));
    DWORD32 dwCount = ntohl(*(DWORD32 *)(buf + 4));
    if (dwCount == 0 || dwCount > 0x1FC1) {
        m_stsz = NULL;
        m_stsz_count = 0;
        return;
    }

    if (m_size == 0) {                      /* 变长 sample */
        m_stsz = new DWORD32[dwCount];
        for (DWORD32 i = 0; i < dwCount; i++) {
            BYTE node[4];
            if (m_hFile->fread(node, 1, 4) != 4)
                break;
            m_stsz[i] = ntohl(*(DWORD32 *)node);
        }
    } else {
        m_stsz = new DWORD32[1];            /* 固定 sample size */
        m_stsz[0] = m_size;
    }
    m_stsz_count = dwCount;
}

void CMP4Read_atom_stco::Read()
{
    /* hdr(8) + version/flags(4) + count(4) + entries */
    m_hFile->fseek(m_start + 12, SEEK_SET);
    BYTE buf[4];
    if (m_hFile->fread(buf, 1, 4) != 4)
        return;
    DWORD32 dwCount = ntohl(*(DWORD32 *)(buf + 0));
    if (dwCount == 0 || dwCount > 0x1FC1) {
        m_stco = NULL;
        m_stco_count = 0;
        return;
    }

    m_stco = new DWORD32[dwCount];
    for (DWORD32 i = 0; i < dwCount; i++) {
        BYTE node[4];
        if (m_hFile->fread(node, 1, 4) != 4)
            break;
        m_stco[i] = ntohl(*(DWORD32 *)node);
    }
    m_stco_count = dwCount;
}

void CMP4Read_atom_stss::Read()
{
    /* hdr(8) + version/flags(4) + count(4) + entries */
    m_hFile->fseek(m_start + 12, SEEK_SET);
    BYTE buf[4];
    if (m_hFile->fread(buf, 1, 4) != 4)
        return;
    DWORD32 dwCount = ntohl(*(DWORD32 *)(buf + 0));
    if (dwCount == 0 || dwCount > 0x1FC1) {
        m_stss = NULL;
        m_stss_count = 0;
        return;
    }

    m_stss = new DWORD32[dwCount];
    for (DWORD32 i = 0; i < dwCount; i++) {
        BYTE node[4];
        if (m_hFile->fread(node, 1, 4) != 4)
            break;
        m_stss[i] = ntohl(*(DWORD32 *)node);
    }
    m_stss_count = dwCount;
}

/* ------------------------------------------------------------------ */
/* CMP4Read_atom_trak                                                  */
/* ------------------------------------------------------------------ */

void CMP4Read_atom_trak::Read()
{
    CMP4Read_atom::Read();

    m_bInit = TRUE;
    m_bVideoTrak = FALSE;
    m_bAmr = FALSE;
    m_bMjpg = FALSE;

    CMP4Read_atom *pHdlr = FindChildAtom("mdia.hdlr");
    if (pHdlr && strncmp(((CMP4Read_atom_hdlr *)pHdlr)->m_handlerType, "vide", 4) == 0) {
        m_bVideoTrak = TRUE;
        m_bMjpg = (FindChildAtom("mdia.minf.stbl.stsd.mjpa") != NULL);
    }
    m_bAmr = (FindChildAtom("mdia.minf.stbl.stsd.samr") != NULL);

    Dump();
    m_stts = (CMP4Read_atom_stts *)FindChildAtom("mdia.minf.stbl.stts");
    m_stsc = (CMP4Read_atom_stsc *)FindChildAtom("mdia.minf.stbl.stsc");
    m_stsz = (CMP4Read_atom_stsz *)FindChildAtom("mdia.minf.stbl.stsz");
    m_stco = (CMP4Read_atom_stco *)FindChildAtom("mdia.minf.stbl.stco");
    m_stss = (CMP4Read_atom_stss *)FindChildAtom("mdia.minf.stbl.stss");

    ASSERT(m_stts && m_stsc && m_stsz && m_stco);
    if (m_bVideoTrak)
        ASSERT(m_stss);
    m_dwFrameIndex = 0;
}

BOOL32 CMP4Read_atom_trak::IsVideoTrak()
{
    ASSERT(m_bInit);
    return m_bVideoTrak;
}

BOOL32 CMP4Read_atom_trak::IsMjpgTrak()
{
    return m_bMjpg;
}

int CMP4Read_atom_trak::GetAudioFrameCount()
{
    ASSERT(m_bInit);
    ASSERT(!IsVideoTrak());
    ASSERT(m_stsz->m_size);
    return m_stsz->m_stsz_count;
}

int CMP4Read_atom_trak::GetFrameCount()
{
    ASSERT(m_bInit);
    if (!m_bVideoTrak)
        return GetAudioFrameCount();
    ASSERT(IsVideoTrak());
    return m_stsz->m_stsz_count;
}

DWORD32 CMP4Read_atom_trak::GetSampleDuration(int nSampleIndex)
{
    ASSERT(m_stts);
    ASSERT(m_stts->m_stts_count > 0);

    DWORD32 dwSum = 0;
    for (UINT i = 0; i < m_stts->m_stts_count; i++) {
        DWORD32 dwCount = m_stts->m_stts[i].SampleCount;
        if (nSampleIndex < (int)dwSum)
            break;
        dwSum += dwCount;
        if (nSampleIndex < (int)dwSum)
            return m_stts->m_stts[i].SampleDuration;
    }
    ASSERT(FALSE);
    return 0;
}

int CMP4Read_atom_trak::GetChunkIndex(int nSampleIndex, int &nChunkIndex, int &nChunkSampleIndex)
{
    nChunkIndex = -1;
    nChunkSampleIndex = -1;

    ASSERT(m_stsc && m_stsc->m_stsc_count > 0);

    UINT nCount = m_stsc->m_stsc_count;
    UINT nSampleBase = 0;
    for (UINT i = 0; i < nCount; i++) {
        UINT nFirstChunk = m_stsc->m_stsc[i].FirstChunk;
        UINT nSamplesPerChunk = m_stsc->m_stsc[i].SamplesPerChunk;
        UINT nNextFirstChunk = (i + 1 < nCount) ? m_stsc->m_stsc[i + 1].FirstChunk
                                                : nFirstChunk + 1;
        UINT nChunkRun = nNextFirstChunk - nFirstChunk;
        if (nChunkRun == 0)
            nChunkRun = 1;
        UINT nSampleInRun = nChunkRun * nSamplesPerChunk;

        if (nSampleIndex >= (int)nSampleBase
            && nSampleIndex < (int)(nSampleBase + nSampleInRun)) {
            int nInRun = nSampleIndex - (int)nSampleBase;
            nChunkIndex = (nFirstChunk - 1) + nInRun / nSamplesPerChunk;
            nChunkSampleIndex = nInRun % nSamplesPerChunk;
            return 0;
        }
        nSampleBase += nSampleInRun;
    }

    DebugTrace("invalid sample index for mp4 file!");
    ASSERT(FALSE);
    return -1;
}

DWORD32 CMP4Read_atom_trak::GetDurationSum(int nVideoFrame)
{
    ASSERT(m_bInit);
    ASSERT(IsVideoTrak());
    ASSERT(m_stts);
    ASSERT(m_stts->m_stts_count > 0);

    DWORD32 dwSum = 0;
    DWORD32 dwDurationSum = 0;
    for (UINT i = 0; i < m_stts->m_stts_count; i++) {
        DWORD32 dwCount = m_stts->m_stts[i].SampleCount;
        if (nVideoFrame < (int)(dwSum + dwCount)) {
            /* 目标落在本段内: 只累计前 (n-dwSum) 帧 */
            dwDurationSum += (DWORD32)(nVideoFrame - (int)dwSum)
                           * m_stts->m_stts[i].SampleDuration;
            break;
        }
        dwDurationSum += dwCount * m_stts->m_stts[i].SampleDuration;
        dwSum += dwCount;
    }
    return dwDurationSum;
}

int CMP4Read_atom_trak::ReadVideoFrame(LPBYTE pFrame, int cbFrame, int &cbRead,
                                       DWORD32 &duration, int skip)
{
    cbRead = 0;
    duration = 0;
    ASSERT(m_bInit);
    ASSERT(IsVideoTrak());

    if (m_dwFrameIndex >= m_stsz->m_stsz_count)
        return -1;

    DWORD32 nSampleSize = (m_stsz->m_size != 0) ? m_stsz->m_size
                                                : m_stsz->m_stsz[m_dwFrameIndex];
    if (cbFrame < (int)nSampleSize) {
        DebugTrace("ReadVideoFrame buf too small,nSampleSize = %d > cbFrame=%d",
                   nSampleSize - 4, cbFrame);
        return nSampleSize;
    }

    duration = GetSampleDuration(m_dwFrameIndex);

    int nChunkIndex = -1, nChunkSampleIndex = -1;
    int ret = GetChunkIndex(m_dwFrameIndex, nChunkIndex, nChunkSampleIndex);
    ASSERT(ret == 0);
    if (ret)
        return -1;

    ASSERT(nChunkIndex >= 0 && nChunkIndex < (int)m_stco->m_stco_count);
    if (m_stco == NULL || m_stco->m_stco == NULL)
        return -1;
    DWORD32 pos = m_stco->m_stco[nChunkIndex];

    if (nChunkSampleIndex > 0) {
        for (int i = 0; i < nChunkSampleIndex; i++)
            pos += m_stsz->m_stsz[m_dwFrameIndex - nChunkSampleIndex + i];
    }

    m_hFile->fseek(pos + 4, SEEK_SET);      /* 跳过 tagMP4SampleHeader 前 4 字节 */
    DWORD32 cb = m_hFile->fread(pFrame, 1, nSampleSize - 4);
    if (cb != nSampleSize - 4)
        return -1;

    cbRead = nSampleSize - 4;
    m_curDuration += duration;
    m_dwFrameIndex++;
    return 0;
}

int CMP4Read_atom_trak::ReadAudioFrame(LPBYTE pFrame, int cbFrame, int &cbRead,
                                       DWORD32 &duration)
{
    cbRead = 0;
    duration = 0;
    ASSERT(m_bInit);
    ASSERT(!IsVideoTrak());

    if (m_dwFrameIndex >= (DWORD32)GetAudioFrameCount())
        return -1;

    DWORD32 nSampleSize = m_stsz->m_size;
    if (cbFrame < (int)nSampleSize) {
        DebugTrace("ReadAudioFrame buf too small,nSampleSize = %d > cbFrame=%d",
                   nSampleSize, cbFrame);
        return nSampleSize;
    }

    if (!m_bAmr)
        duration = 160;                     /* ulaw 20ms */
    else
        duration = GetSampleDuration(m_dwFrameIndex);

    int nChunkIndex = -1, nChunkSampleIndex = -1;
    int ret = GetChunkIndex(m_dwFrameIndex, nChunkIndex, nChunkSampleIndex);
    ASSERT(ret == 0);
    if (ret)
        return -1;

    ASSERT(nChunkIndex >= 0 && nChunkIndex < (int)m_stco->m_stco_count);
    if (m_stco == NULL || m_stco->m_stco == NULL)
        return -1;
    DWORD32 pos = m_stco->m_stco[nChunkIndex];

    if (nChunkSampleIndex > 0)
        pos += nChunkSampleIndex * nSampleSize;

    m_hFile->fseek(pos, SEEK_SET);
    DWORD32 cb = m_hFile->fread(pFrame, 1, nSampleSize);
    if (cb != nSampleSize)
        return -1;

    cbRead = nSampleSize;
    m_curDuration += duration;
    m_dwFrameIndex++;
    return 0;
}

BOOL32 CMP4Read_atom_trak::IsIFrame(int nVideoFrameIndex)
{
    ASSERT(m_bInit);
    ASSERT(IsVideoTrak());

    if (nVideoFrameIndex < 0)
        return FALSE;
    if (nVideoFrameIndex >= GetFrameCount())
        return FALSE;

    if (m_stss == NULL || m_stss->m_stss == NULL)
        return TRUE;
    if (m_bMjpg)
        return TRUE;

    UINT nCount = m_stss->m_stss_count;
    if (nCount <= 0)
        return FALSE;

    DWORD32 v = m_stss->m_stss[0];
    if (v == (DWORD32)(nVideoFrameIndex + 1))
        return TRUE;
    if (nVideoFrameIndex < (int)v)
        return FALSE;
    for (UINT i = 1; i < nCount; i++) {
        DWORD32 v2 = m_stss->m_stss[i];
        if (v2 == (DWORD32)(nVideoFrameIndex + 1))
            return TRUE;
        if (nVideoFrameIndex < (int)v2)
            return FALSE;
    }
    return FALSE;
}

int CMP4Read_atom_trak::Seek(DWORD32 durationSeek)
{
    if (m_stts == NULL || m_stts->m_stts_count == 0)
        return -1;

    DWORD32 dwSum = 0;
    DWORD32 nFrame = 0;
    for (UINT i = 0; i < m_stts->m_stts_count; i++) {
        DWORD32 nCount = m_stts->m_stts[i].SampleCount;
        DWORD32 nDuration = m_stts->m_stts[i].SampleDuration;
        DWORD32 nEnd = dwSum + nCount * nDuration;

        if (durationSeek < dwSum) {
            nFrame += nCount;
            dwSum = nEnd;
            continue;
        }
        if (durationSeek < nEnd) {
            if (nDuration < 2) {
                DWORD32 n = 0;
                dwSum += n * nDuration;
                nFrame += n;
            } else {
                DWORD32 n = (durationSeek - dwSum + nDuration / 2) / nDuration;
                nFrame += n;
                dwSum += n * nDuration;
            }
            m_curDuration = dwSum;
            m_dwFrameIndex = nFrame;

            if (nFrame >= (DWORD32)GetFrameCount()) {
                m_dwFrameIndex = GetFrameCount() - 1;
                return 0;
            }
            return 0;
        }
        nFrame += nCount;
        dwSum = nEnd;
    }
    return -1;
}

DWORD32 CMP4Read_atom_trak::GetCurDuration()
{
    return m_curDuration;
}

int CMP4Read_atom_trak::GetCurFrame()
{
    return m_dwFrameIndex - 1;
}

int CMP4Read_atom_trak::Test()
{
    ASSERT(m_bInit);
    ASSERT(IsVideoTrak());
    return 0;
}

/* ------------------------------------------------------------------ */
/* CMP4Read                                                            */
/* ------------------------------------------------------------------ */

CMP4Read::CMP4Read()
{
    m_iFile = NULL;
    m_cbFile = 0;
    m_pRootAtom = NULL;
    m_pVideoTrak = NULL;
    m_pAudioTrak = NULL;
}

CMP4Read::~CMP4Read()
{
    Close();
}

int CMP4Read::Close()
{
    if (m_pRootAtom) {
        delete m_pRootAtom;
        m_pRootAtom = NULL;
    }

    if (m_iFile) {
        /* 仅当动态类型是 CReadFile 才负责 delete(Attach 的外部句柄不动) */
        CReadFile *p = dynamic_cast<CReadFile *>(m_iFile);
        if (p) {
            delete p;
        }
        m_iFile = NULL;
    }

    memset(&m_vi, 0, sizeof(m_vi));
    memset(&m_ai, 0, sizeof(m_ai));
    m_cbFile = 0;
    m_pVideoTrak = NULL;
    m_pAudioTrak = NULL;
    return 0;
}

int CMP4Read::Open(const char *pszFile)
{
    ASSERT(!m_iFile);
    if (pszFile == NULL || pszFile[0] == '\0')
        return -1;

    CReadFile *pFile = CReadFile::CreateInstance(pszFile, "rb");
    if (pFile == NULL) {
        DebugTrace("fail to open mp4 file:[%s]", pszFile);
        return -1;
    }
    m_iFile = pFile;
    return OpenHelper();
}

int CMP4Read::Attach(IReadFile *iReadFile)
{
    ASSERT(m_iFile == NULL);
    if (iReadFile == NULL)
        return -1;
    if (!iReadFile->IsOpen())
        return -1;
    m_iFile = iReadFile;
    return OpenHelper();
}

int CMP4Read::OpenHelper()
{
    int cv = CheckValid();
    if (cv) {
        DebugTrace("invalid mp4 file");
        Close();
        return -1;
    }

    ParseAtom();
    int ncTrak = GetTrakCount();
    if (ncTrak - 1 >= 2) {
        DebugTrace("ncTrak=%d", ncTrak);
        Close();
        return -1;
    }

    m_pVideoTrak = FindVideoTrak();
    m_pAudioTrak = FindAudioTrak();

    if (m_pVideoTrak) {
        m_vi.video_type = eVideoType_None;

        CMP4Read_atom_tkhd *pTkhd =
            (CMP4Read_atom_tkhd *)m_pVideoTrak->FindChildAtom("tkhd");
        if (pTkhd) {
            m_vi.bValid = TRUE;
            m_vi.width = pTkhd->m_width;
            m_vi.height = pTkhd->m_height;
            m_vi.duration = pTkhd->m_duration;
            m_vi.timescale = 90000;
            m_vi.frame_count = m_pVideoTrak->GetFrameCount();
            m_vi.fps = 25.0;
        }

        CMP4Read_atom_mdhd *pMdhd =
            (CMP4Read_atom_mdhd *)m_pVideoTrak->FindChildAtom("mdia.mdhd");
        if (pMdhd && pMdhd->m_timescale) {
            m_vi.timescale = pMdhd->m_timescale;
            m_vi.duration = pMdhd->m_duration;
            m_vi.fps = (double)m_vi.frame_count
                     / ((double)m_vi.duration / (double)m_vi.timescale);
        }

        if (m_pVideoTrak->FindChildAtom("mdia.minf.stbl.stsd.mp4v"))
            m_vi.video_type = eVideoType_Mpeg4;
        else if (m_pVideoTrak->FindChildAtom("mdia.minf.stbl.stsd.avc1"))
            m_vi.video_type = eVideoType_H264;
        else if (m_pVideoTrak->FindChildAtom("mdia.minf.stbl.stsd.hvc1"))
            m_vi.video_type = eVideoType_H265;
        else if (m_pVideoTrak->FindChildAtom("mdia.minf.stbl.stsd.mjpa"))
            m_vi.video_type = eVideoType_Mjpg;
    }

    if (m_pAudioTrak) {
        m_ai.bValid = FALSE;
        BOOL32 supportedAudio = FALSE;

        if (m_pAudioTrak->FindChildAtom("mdia.minf.stbl.stsd.ulaw")) {
            m_ai.type = RTP_TYPE_ULAW;
            supportedAudio = TRUE;
        } else if (m_pAudioTrak->FindChildAtom("mdia.minf.stbl.stsd.alaw")) {
            m_ai.type = RTP_TYPE_ALAW;
            supportedAudio = TRUE;
        } else if (m_pAudioTrak->FindChildAtom("mdia.minf.stbl.stsd.samr")) {
            m_ai.type = RTP_TYPE_AMR;
            supportedAudio = TRUE;
        }

        CMP4Read_atom_tkhd *pTkhd =
            (CMP4Read_atom_tkhd *)m_pAudioTrak->FindChildAtom("tkhd");
        if (pTkhd && supportedAudio) {
            m_ai.bValid = TRUE;
            m_ai.duration = pTkhd->m_duration;
            m_ai.frame_count = m_pAudioTrak->GetFrameCount();
        }
        CMP4Read_atom_mdhd *pMdhd =
            (CMP4Read_atom_mdhd *)m_pAudioTrak->FindChildAtom("mdia.mdhd");
        if (pMdhd && pMdhd->m_timescale)
            m_ai.duration = pMdhd->m_duration;

        if (!m_ai.bValid)
            m_pAudioTrak = NULL;
    }

    m_iFile->fseek(0, SEEK_SET);

    if (m_vi.video_type == eVideoType_None) {
        Close();
        return -1;
    }
    return 0;
}

int CMP4Read::CheckValid()
{
    if (m_iFile == NULL)
        return -1;

    m_cbFile = m_iFile->GetFileSize();
    if (m_cbFile == 0)
        return -1;

    m_iFile->fseek(0, SEEK_SET);

    DWORD32 posMoov = (DWORD32)-1;
    while (1) {
        long pos = m_iFile->ftell();
        BYTE buf[8];
        if (m_iFile->fread(buf, 1, 8) != 8)
            break;
        DWORD32 dwSize = ntohl(*(DWORD32 *)buf);
        if (dwSize < 8)
            return -1;
        if (pos + (long)dwSize > (long)m_cbFile)
            return -1;
        if (strncmp((char *)&buf[4], "moov", 4) == 0)
            posMoov = pos;
        if (pos + dwSize == m_cbFile)
            break;
        m_iFile->fseek(pos + dwSize, SEEK_SET);
    }

    if (posMoov == (DWORD32)-1)
        return -1;

    m_iFile->fseek(posMoov, SEEK_SET);
    return 0;
}

int CMP4Read::ParseAtom()
{
    ASSERT(!m_pRootAtom);
    m_pRootAtom = CMP4Read_atom::CreateAtom(NULL);
    m_pRootAtom->SetFile(m_iFile);
    m_pRootAtom->SetStart(0);
    m_pRootAtom->SetSize(m_cbFile);
    m_pRootAtom->SetEnd(m_cbFile);
    m_pRootAtom->m_bHasChildAtom = TRUE;    /* 根容器强制可解析 */
    m_pRootAtom->Read();
    return 0;
}

void CMP4Read::DumpAtom()
{
}

int CMP4Read::GetTrakCount()
{
    ASSERT(m_pRootAtom);
    char szTrak[64];
    int i;
    for (i = 0; i < 100; i++) {
        snprintf(szTrak, sizeof(szTrak) - 1, "moov.trak[%d]", i);
        if (m_pRootAtom->FindChildAtom(szTrak) == NULL)
            break;
    }
    return i;
}

CMP4Read_atom_trak *CMP4Read::FindVideoTrak()
{
    ASSERT(m_pRootAtom);
    char szTrak[64];
    for (int i = 0; i < 2; i++) {
        snprintf(szTrak, sizeof(szTrak) - 1, "moov.trak[%d]", i);
        CMP4Read_atom_trak *p =
            (CMP4Read_atom_trak *)m_pRootAtom->FindChildAtom(szTrak);
        if (p == NULL)
            continue;
        if (((CMP4Read_atom_trak *)p)->IsVideoTrak())
            return (CMP4Read_atom_trak *)p;
    }
    return NULL;
}

CMP4Read_atom_trak *CMP4Read::FindAudioTrak()
{
    ASSERT(m_pRootAtom);
    char szTrak[64];
    for (int i = 0; i < 2; i++) {
        snprintf(szTrak, sizeof(szTrak) - 1, "moov.trak[%d]", i);
        CMP4Read_atom_trak *p =
            (CMP4Read_atom_trak *)m_pRootAtom->FindChildAtom(szTrak);
        if (p == NULL)
            continue;
        if (!((CMP4Read_atom_trak *)p)->IsVideoTrak())
            return (CMP4Read_atom_trak *)p;
    }
    return NULL;
}

int CMP4Read::GetVideoInfo(tagMP4VideoInfo &vi)
{
    memset(&vi, 0, sizeof(vi));
    if (!m_vi.bValid)
        return -1;
    vi = m_vi;
    return 0;
}

int CMP4Read::GetAudioInfo(tagMP4AudioInfo &ai)
{
    memset(&ai, 0, sizeof(ai));
    if (!m_ai.bValid)
        return -1;
    ai = m_ai;
    return 0;
}

int CMP4Read::ReadVideoFrame(LPBYTE pFrame, int cbFrame, int &cbRead,
                             DWORD32 &duration, int skip)
{
    ASSERT(m_pVideoTrak != NULL);
    return m_pVideoTrak->ReadVideoFrame(pFrame, cbFrame, cbRead, duration, skip);
}

int CMP4Read::ReadAudioFrame(LPBYTE pFrame, int cbFrame, int &cbRead,
                             DWORD32 &duration)
{
    if (m_pAudioTrak == NULL)
        return -1;
    return m_pAudioTrak->ReadAudioFrame(pFrame, cbFrame, cbRead, duration);
}

BOOL32 CMP4Read::IsIFrame(int nVideoFrameIndex)
{
    if (m_pVideoTrak == NULL) {
        ASSERT(FALSE);
        return FALSE;
    }
    if (!m_vi.bValid)
        return FALSE;
    if (nVideoFrameIndex < 0)
        return FALSE;
    if (nVideoFrameIndex >= (int)m_vi.frame_count)
        return FALSE;
    return m_pVideoTrak->IsIFrame(nVideoFrameIndex);
}

int CMP4Read::GetCurVideoFrame()
{
    if (m_pVideoTrak == NULL) {
        ASSERT(FALSE);
        return -1;
    }
    return m_pVideoTrak->GetCurFrame();
}

DWORD32 CMP4Read::GetCurVideoDuration()
{
    ASSERT(m_pVideoTrak);
    return m_pVideoTrak->GetCurDuration();
}

DWORD32 CMP4Read::GetCurAudioDuration()
{
    ASSERT(m_pAudioTrak);
    return m_pAudioTrak->GetCurDuration();
}

int CMP4Read::Seek(DWORD32 durationVideoSeek)
{
    if (m_pVideoTrak == NULL)
        return 0;
    int ret = m_pVideoTrak->Seek(durationVideoSeek);

    if (m_pAudioTrak) {
        /* 90000 -> 8000 timescale 换算 */
        double d = (double)(int)durationVideoSeek * 8000.0 / 90000.0;
        DWORD32 dwAudioSeek;
        if (d < 2147483648.0)
            dwAudioSeek = (DWORD32)(long)d;
        else
            dwAudioSeek = (DWORD32)((long)(d - 2147483648.0)) | 0x80000000;
        ret |= m_pAudioTrak->Seek(dwAudioSeek);
    }
    return ret;
}

int CMP4Read::SeekToFrame(int nVideoFrame)
{
    if (m_pVideoTrak == NULL)
        return -1;
    if (nVideoFrame < 0)
        return -1;
    if (nVideoFrame >= m_pVideoTrak->GetFrameCount())
        return -1;
    DWORD32 dwDuration = m_pVideoTrak->GetDurationSum(nVideoFrame);
    return Seek(dwDuration);
}

int CMP4Read::SeekToIFrame()
{
    if (m_pVideoTrak == NULL)
        return -1;
    int n = m_pVideoTrak->GetCurFrame();
    int nLimit = m_vi.frame_count;
    if (n >= nLimit)
        n = nLimit - 1;
    if (n < 0)
        return -1;
    while (n < nLimit) {
        if (IsIFrame(n))
            return SeekToFrame(n);
        n++;
    }
    return -1;
}

int CMP4Read::SeekToPrevIFrame()
{
    if (m_pVideoTrak == NULL)
        return -1;
    int n = m_pVideoTrak->GetCurFrame() - 1;
    if (n < 0)
        return -1;
    while (n >= 0) {
        if (IsIFrame(n))
            return SeekToFrame(n);
        n--;
    }
    return -1;
}

int CMP4Read::GetIndexSplNum(char trakType, int &currMp4SampleIndex, int &currMp4SampleSum)
{
    if (trakType == 0) {                    /* audio */
        currMp4SampleIndex = m_pAudioTrak->GetCurFrame();
        currMp4SampleSum = m_pAudioTrak->GetFrameCount();
        return 0;
    } else if (trakType == 1) {             /* video */
        currMp4SampleIndex = m_pVideoTrak->GetCurFrame();
        currMp4SampleSum = m_pVideoTrak->GetFrameCount();
        return 0;
    }
    printf("\t(%s-%d):\tFind a exception, trakType = %d!!!\n",
           "src/libmp4.cpp", __LINE__, trakType);
    return -1;
}

int CMP4Read::GetExtData(eExtData type, LPBYTE pBuf, int cbBuf, int &cbDataBytes)
{
    cbDataBytes = 0;
    if (!m_vi.bValid)
        return -1;
    if (m_vi.video_type != eVideoType_H264 && m_vi.video_type != eVideoType_H265)
        return -1;

    CMP4Read_atom_trak *pTrak = FindVideoTrak();
    if (pTrak == NULL)
        return -1;

    LPBYTE pData = NULL;
    int cbData = 0;

    if (m_vi.video_type == eVideoType_H264) {
        CMP4Read_atom_avcC *pAvcC = (CMP4Read_atom_avcC *)
            pTrak->FindChildAtom("mdia.minf.stbl.stsd.avc1.avcC");
        if (pAvcC == NULL)
            return -1;
        if (type == eExtData_sps) {
            pData = pAvcC->m_sps;
            cbData = pAvcC->m_sps_count;
        } else if (type == eExtData_pps) {
            pData = pAvcC->m_pps;
            cbData = pAvcC->m_pps_count;
        } else {
            return -1;
        }
    } else {                                /* H265 */
        CMP4Read_atom_hvcC *pHvcC = (CMP4Read_atom_hvcC *)
            pTrak->FindChildAtom("mdia.minf.stbl.stsd.hvc1.hvcC");
        if (pHvcC == NULL)
            return -1;
        if (type == eExtData_sps) {
            pData = pHvcC->m_sps;
            cbData = pHvcC->m_sps_count;
        } else if (type == eExtData_pps) {
            pData = pHvcC->m_pps;
            cbData = pHvcC->m_pps_count;
        } else {
            pData = pHvcC->m_vps;
            cbData = pHvcC->m_vps_count;
        }
    }

    if (pData == NULL)
        return -1;
    cbDataBytes = cbData;
    if (cbData == 0)
        return -1;
    if (cbBuf < cbData)
        return -1;
    memcpy(pBuf, pData, cbData);
    return 0;
}

/* ------------------------------------------------------------------ */
/* CMP4Repair                                                          */
/* ------------------------------------------------------------------ */

CMP4Repair::CMP4Repair()
{
    m_hFile = NULL;
    m_szFile = NULL;
    m_fs = eMP4File_Fail;
    m_pos_jcox = 0;
    m_pos_mdat = 0;
    m_pos_moov = 0;
    m_cbFile = 0;
    m_jcox_size = 0;
}

CMP4Repair::~CMP4Repair()
{
    Close();
}

void CMP4Repair::Close()
{
    if (m_hFile) {
        fclose(m_hFile);
        m_hFile = NULL;
    }
    m_fs = eMP4File_Fail;
    m_pos_jcox = m_pos_mdat = m_pos_moov = m_jcox_size = m_cbFile = 0;
    m_szFile = NULL;
}

eMP4FileStatus CMP4Repair::GetMP4FileStatus()
{
    return m_fs;
}

int CMP4Repair::Open(const char *pszMP4File)
{
    if (m_hFile) {
        ASSERT(FALSE);
        return -1;
    }

    m_szFile = (char *)pszMP4File;
    FILE *f = fopen(pszMP4File, "r+b");
    if (f == NULL) {
        DebugTrace("fail to open mp4 file:[%s]", pszMP4File);
        return -1;
    }
    m_hFile = f;
    m_fs = eMP4File_Unknown;

    struct stat st;
    if (stat(pszMP4File, &st) != 0)
        m_cbFile = 0;
    else
        m_cbFile = st.st_size;

    long pos = 0;
    BOOL32 bFoundMdat = FALSE;
    while (1) {
        if (fseek(m_hFile, pos, SEEK_SET) != 0)
            break;

        BYTE buf[9];
        buf[8] = 0;
        if (fread(buf, 1, 4, m_hFile) != 4)
            break;
        DWORD32 dwSize = ntohl(*(DWORD32 *)buf);
        if (dwSize < 8)
            dwSize = 8;
        if (pos + dwSize > m_cbFile) {
            DebugTrace("atom out of mp4 file end!");
            /* 已识别到 JCO 状态时不覆盖(崩溃文件的 mdat 占位 size 会触发此分支) */
            break;
        }

        fread(buf + 4, 1, 4, m_hFile);
        const char *atomType = (const char *)buf + 4;
        if (strcmp(atomType, "mdat") == 0) {
            m_pos_mdat = pos;
            bFoundMdat = TRUE;
        } else if (strcmp(atomType, "moov") == 0) {
            m_pos_moov = pos;
        } else if (strcmp(atomType, "JCOK") == 0
                || strcmp(atomType, "JCOX") == 0
                || strcmp(atomType, "JCOR") == 0) {
            m_fs = (buf[7] == 'K') ? eMP4File_JCOK
                 : (buf[7] == 'X') ? eMP4File_JCOX : eMP4File_JCOR;
            m_pos_jcox = pos;
            m_jcox_size = dwSize;
            if (m_jcox_size < 9)
                break;                      /* 异常 JCO box: 停止扫描 */
        }

        pos += dwSize;
    }

    if (!bFoundMdat)
        m_fs = eMP4File_Unknown;
    return 0;
}

int CMP4Repair::Repair()
{
    if (m_hFile == NULL)
        return -1;
    if (m_fs != eMP4File_JCOX)
        return -1;
    if (m_pos_mdat == 0)
        return -1;

    /* 读 JCOX 里的 trak 描述, 重建 CMP4Write 状态 */
    fseek(m_hFile, m_pos_jcox + 8, SEEK_SET);

    DWORD32 dwTrakCount = 0;
    DWORD32 dwTmp = 0;
    {
        BYTE buf[4];
        if (fread(buf, 1, 4, m_hFile) != 4)
            return -1;
        dwTrakCount = ntohl(*(DWORD32 *)buf);
        if (fread(buf, 1, 4, m_hFile) != 4)
            return -1;
        dwTmp = ntohl(*(DWORD32 *)buf);
    }

    CMP4Write w;
    w.m_hFile = m_hFile;
    w.m_dwFlags |= MP4F_ATTACH;

    DWORD32 dwVideoType = 0;
    DWORD32 dwAudioType = 0;
    int nTrak = 0;

    while (nTrak < (int)dwTmp) {
        /* JCOX 描述符布局(与 addAtom_JCOK 写端一致):
         * video: trakid(4) handler(4) "H264"/"H265"(4) cx(4) cy(4) timescale(4)
         *        spropLen(4) sprop(...)
         * audio: trakid(4) handler(4) "ULAW"(4) */
        BYTE szDesc[0x1C];
        memset(szDesc, 0, sizeof(szDesc));
        if (fread(szDesc, 1, 12, m_hFile) != 12)
            break;

        DWORD32 dwType = ntohl(*(DWORD32 *)(szDesc + 0));
        char handler[5];
        memcpy(handler, szDesc + 4, 4);
        handler[4] = 0;
        char fourcc[5];
        memcpy(fourcc, szDesc + 8, 4);
        fourcc[4] = 0;
        DWORD32 dwW = 0;
        DWORD32 dwH = 0;

        BYTE *pExtra = NULL;
        if (strncmp(handler, "vide", 4) == 0) {
            if (fread(szDesc + 12, 1, 16, m_hFile) != 16)
                break;
            dwW = ntohl(*(DWORD32 *)(szDesc + 12));
            dwH = ntohl(*(DWORD32 *)(szDesc + 16));
            DWORD32 cbExtra = ntohl(*(DWORD32 *)(szDesc + 24));
            if (cbExtra != 0 && cbExtra < 8192) {
                int cbTerm = (strncmp(fourcc, "H265", 4) == 0) ? 5 : 0;
                pExtra = new BYTE[cbExtra + 1 + cbTerm + 1];
                if (fread(pExtra, 1, cbExtra, m_hFile) != cbExtra) {
                    delete[] pExtra;
                    pExtra = NULL;
                    break;
                }
                if (cbTerm)
                    memcpy(pExtra + cbExtra, ";HEVC", 5);
                pExtra[cbExtra + cbTerm] = 0;
            }
        }

        int ret;
        if (strncmp(handler, "vide", 4) == 0) {
            ret = w.InitVideo(dwType, CSize(dwW, dwH), (const char *)pExtra);
            dwVideoType = dwType;
        } else {
            ret = w.InitAudio(dwType);
            dwAudioType = dwType;
        }
        ASSERT(ret == 0);
        if (pExtra) { delete[] pExtra; pExtra = NULL; }
        nTrak++;
    }

    CMP4Trak *pVideoTrak = w.FindVideoTrak();
    CMP4Trak *pAudioTrak = w.FindAudioTrak();

    fseek(m_hFile, m_pos_mdat + 8, SEEK_SET);

    DWORD32 pos_mdat_end = m_pos_moov ? m_pos_moov : m_cbFile;

    /* 扫描 mdat 内 tagMP4SampleHeader, 重建各 trak 的 stsc/stsz/stco */
    while (1) {
        DWORD32 pos = ftell(m_hFile);
        DWORD32 posNextSample = pos + 8;
        if (posNextSample >= pos_mdat_end)
            break;

        /* 原库目标为 MIPS little-endian，24 位位域按低字节在前落盘。 */
        BYTE shBuf[8];
        if (fread(shBuf, 1, 8, m_hFile) != 8)
            break;

        BYTE nTrakId = shBuf[0];
        DWORD32 dwSize = (DWORD32)shBuf[1] | ((DWORD32)shBuf[2] << 8)
                         | ((DWORD32)shBuf[3] << 16);
        BYTE flags = shBuf[4];
        DWORD32 dwDur = (DWORD32)shBuf[5] | ((DWORD32)shBuf[6] << 8)
                        | ((DWORD32)shBuf[7] << 16);

        if (posNextSample + dwSize > pos_mdat_end)
            break;

        if (nTrakId == (BYTE)dwVideoType) {
            if (pVideoTrak == NULL)
                break;
            pVideoTrak->OnNewDuration(dwDur);
            tagMP4Node_stsc *pNode = new tagMP4Node_stsc;
            pNode->FirstChunk = pVideoTrak->m_lst_stco.size() + 1;
            pNode->SamplesPerChunk = 1;
            pNode->SampleDescriptionID = 1;
            pVideoTrak->m_lst_stsc.push_back(pNode);
            /* stco points to the standard NAL length after the private header. */
            pVideoTrak->m_lst_stco.push_back(pos + 8);
            pVideoTrak->m_lst_stsz.push_back(dwSize + 4);
            if (flags & 1)
                pVideoTrak->m_lst_stss.push_back(pVideoTrak->m_lst_stsz.size());
            posNextSample += 4 + dwSize; /* NAL length prefix + payload */
            fseek(m_hFile, posNextSample, SEEK_SET);
        } else if (nTrakId == (BYTE)dwAudioType) {
            if (pAudioTrak == NULL)
                break;
            pAudioTrak->OnNewDuration(dwDur);
            tagMP4Node_stsc *pNode = new tagMP4Node_stsc;
            pNode->FirstChunk = pAudioTrak->m_lst_stco.size() + 1;
            pNode->SamplesPerChunk = 1;
            pNode->SampleDescriptionID = 1;
            pAudioTrak->m_lst_stsc.push_back(pNode);
            pAudioTrak->m_lst_stsz.push_back(dwSize);
            /* 音频读端: fseek(stco) 直读 -> stco=数据起点(头之后) */
            pAudioTrak->m_lst_stco.push_back(posNextSample);
            if (flags & 1)
                pAudioTrak->m_stsz_count++;
            posNextSample += dwSize;
            fseek(m_hFile, posNextSample, SEEK_SET);
        } else {
            break;
        }
    }

    fseek(m_hFile, m_pos_moov ? m_pos_moov : m_cbFile, SEEK_SET);
    w.m_pos_mdat = m_pos_mdat;
    w.m_pos_jcok = m_pos_jcox;
    w.m_pos_moov = m_pos_moov;
    w.Repair();

    w.m_hFile = NULL;                       /* 借用的句柄不 fclose */
    return 0;
}
