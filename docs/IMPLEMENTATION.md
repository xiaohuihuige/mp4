# libmp4 重建版实现原理

## 1. 项目目标

本项目根据 `libmp4.a`、`libmp4.o`、DWARF 调试信息和
`inc/libmp4.h` 重建 C++ 实现。原目标文件是 MIPS32r2 小端格式，当前实现位于
`src/libmp4.cpp`，目标是保持公开接口和主要业务行为兼容，而不是恢复逐字符相同的
原始源码。

主要能力包括：

- H.264、H.265、MPEG-4 Visual 和 MJPEG 视频封装与读取；
- ULAW、ALAW 和 AMR-NB 音频封装与读取；
- MP4 Atom 生成和解析；
- 视频帧、音频帧、关键帧和时间定位；
- SPS、PPS、VPS 等解码配置读取；
- 使用私有 `JCOX` 元数据修复异常中止的录像文件。

## 2. MP4 容器原理

### 2.1 MP4 是容器而不是编码格式

MP4 基于 ISO Base Media File Format。它不负责压缩画面或声音，而是把已经编码的
H.264、H.265、AAC、AMR 等数据组织成可定位、可同步、可播放的文件。

编码器产生压缩帧，MP4 封装器负责保存两类信息：

- 媒体数据：压缩后的视频 NAL、音频帧等；
- 元数据：轨道类型、编码配置、每帧大小、位置、时长和关键帧索引。

播放器不需要从头扫描所有媒体数据。它先读取元数据，计算目标 sample 的文件偏移，
然后直接读取并送入解码器。

### 2.2 Box/Atom 结构

MP4 由嵌套的 box 组成。Apple QuickTime 文档常称其为 Atom，本项目沿用 Atom 名称。
普通 Atom 的头部是：

```text
offset  size  description
0       4     box size，大端整数，包含头部
4       4     box type，例如 "moov"
8       ...   payload 或子 box
```

例如：

```text
00 00 00 1C 66 74 79 70 ...
| size=28 |  f  t  y  p |
```

解析器必须先验证 `size >= 8`，并确保 `当前位置 + size` 不超过父 box 或文件末尾，
否则损坏的 size 可能造成越界读取或死循环。

### 2.3 顶层布局

典型 MP4 顶层结构是：

```text
ftyp    文件品牌和兼容格式
mdat    编码后的媒体 sample
moov    播放所需的轨道和索引
```

`ftyp` 告诉播放器文件遵循哪些格式约定；`mdat` 只保存媒体字节，本身通常不包含
足够的时间和定位信息；`moov` 保存播放器理解 `mdat` 所需的全部索引。

`moov` 可以位于 `mdat` 前面或后面。录像设备通常边录边追加 `mdat`，结束时才知道
最终 sample 数量和偏移，所以常在文件尾写 `moov`。这也是异常断电后文件无法播放的
主要原因：媒体字节可能仍在，但 `moov` 尚未生成。

### 2.4 Movie、Track 和 Sample

一个 MP4 movie 可以包含多条 track：

```text
movie
  video track
    sample 0
    sample 1
    ...
  audio track
    sample 0
    sample 1
    ...
```

sample 是索引和读取的基本单位。对本库支持的格式：

- H.264/H.265 sample 通常是一帧或一个 access unit；
- MJPEG sample 是一张 JPEG 图片；
- ULAW/ALAW sample 是一段固定长度 PCM 压扩数据；
- AMR sample 是一个 AMR-NB 压缩帧。

sample 可以组织到 chunk 中。chunk 是文件存储和寻址单位，一个 chunk 可以包含一个
或多个连续 sample。sample 表负责完成以下映射：

```text
sample index
    -> stsc 找到 chunk 及 sample 在 chunk 内的序号
    -> stco 找到 chunk 文件偏移
    -> stsz 累加前置 sample 大小
    -> 得到 sample 的最终文件位置和长度
```

### 2.5 五张核心 Sample 表

#### stsz：Sample Size

`stsz` 保存 sample 数量和大小。如果所有 sample 等长，只保存一个固定大小；否则保存
每个 sample 的独立大小。

```text
sample_size = 0
sample_count = 3
sizes = [1200, 800, 950]
```

H.264/H.265 通常是变长 sample，ULAW 常是固定大小 sample。

#### stco：Chunk Offset

`stco` 保存每个 chunk 相对文件开头的 32 位绝对偏移。大文件格式还定义了 64 位
`co64`，但当前库主要实现 `stco`。

#### stsc：Sample To Chunk

`stsc` 使用分段规则描述每个 chunk 包含多少 sample：

```text
first_chunk = 1, samples_per_chunk = 1
```

表示从第一个 chunk 开始，每个 chunk 一个 sample。本库写入器主要采用这种简单布局。

#### stts：Decoding Time To Sample

`stts` 对相同 duration 的连续 sample 做游程压缩：

```text
sample_count = 90
sample_duration = 3000
```

视频时间基准为 90000 时，这表示 90 帧、每帧 `3000/90000` 秒，即 30 fps、3 秒。

sample `N` 的解码起始时间为：

```text
DTS(N) = duration(0) + duration(1) + ... + duration(N-1)
```

#### stss：Sync Sample

`stss` 保存可独立解码的关键帧编号，编号从 1 开始。Seek 通常先根据 `stts` 找目标
时间，再通过 `stss` 回退或前进到关键帧，避免从依赖其他帧的 P/B 帧直接解码。

### 2.6 时间基准和同步

MP4 不直接把时间存成浮点秒数，而是使用整数时间基准：

```text
秒数 = timestamp / timescale
```

例如：

```text
video timescale = 90000
video timestamp = 270000
时间 = 3 秒

audio timescale = 8000
audio timestamp = 24000
时间 = 3 秒
```

音视频使用不同 timescale，但换算成秒后位于同一 movie 时间轴。联合 Seek 时必须先把
视频目标时间换算到音频 timescale，不能直接把视频 timestamp 用于音频轨道。

`mdhd` 保存轨道 timescale 和 duration；`mvhd` 保存 movie 级时间基准和总时长；
`tkhd` 保存轨道在 movie 时间轴上的显示属性和持续时间。

本库只处理 DTS/duration 表，没有实现用于 B 帧显示重排的 `ctts`。因此它更适合
无 B 帧或解码顺序与显示顺序一致的设备录像流。

### 2.7 H.264/H.265 在 MP4 中的存储

Annex-B H.264 使用起始码分隔 NAL：

```text
00 00 00 01 67 ... SPS
00 00 00 01 68 ... PPS
00 00 00 01 65 ... IDR
```

MP4 中通常不保存 Annex-B 起始码，而使用长度前缀：

```text
00 00 03 A0 [NAL payload, 0x3A0 bytes]
```

长度字段大小由 `avcC.lengthSizeMinusOne` 决定，本库写 `0xFF`，表示 4 字节长度。
SPS/PPS 不必在每个关键帧前重复，它们存放在 `avcC` 中，播放器初始化 H.264 解码器
时读取。H.265 对应 `hvcC`，并保存 VPS、SPS 和 PPS 数组。

从 Annex-B 封装到 MP4 的基本过程是：

1. 查找 `00 00 01` 或 `00 00 00 01` 起始码；
2. 提取 SPS/PPS/VPS，生成 `avcC/hvcC`；
3. 对每个媒体 NAL 去掉起始码；
4. 写入大端 NAL 长度和 NAL payload；
5. 把 IDR 等关键帧编号写入 `stss`；
6. 根据输入时间戳生成 `stts`。

### 2.8 播放器读取过程

播放器打开 MP4 后通常执行：

```text
读取 ftyp
  -> 查找 moov
  -> 枚举 trak
  -> 读取 stsd，初始化对应解码器
  -> 读取 stts/stss/stsc/stsz/stco
  -> 计算下一个 sample 的偏移和大小
  -> 从 mdat 读取 sample
  -> 按 DTS 调度音频和视频解码
```

Seek 到第 `T` 秒时：

```text
T * timescale
  -> stts 得到目标 sample
  -> stss 得到可解码关键帧
  -> stsc/stco/stsz 得到文件偏移
  -> fseek 后开始读取和解码
```

### 2.9 为什么异常 MP4 可以修复

标准 MP4 的 `mdat` 通常只有媒体 payload。如果 `moov` 丢失，仅靠字节流很难可靠恢复
每帧的轨道、长度、duration 和关键帧属性。

本库在可恢复模式下为每个 sample 增加私有头，相当于把生成 `moov` 所需的最小信息
同步保存在 `mdat` 内：

```text
sample header: trakid + size + flags + duration
standard sample length (video)
sample data
sample header
standard sample length (video)
sample data
...
```

修复器扫描这些记录即可重新生成五张 sample 表。因此其本质不是“猜测损坏的 MP4”，
而是使用录制阶段提前写入的日志恢复索引。

## 3. 代码结构

| 类 | 职责 |
| --- | --- |
| `CMP4Base` | 大端整数、Atom 基础写入、Base64、帧类型判断 |
| `CBitStream` | 按位读取和写入，MPEG-4 配置解析基础 |
| `CMpeg4BitStream` | MPEG-4 Visual Object/VOL 解析 |
| `CMP4Trak` | 单条音频或视频轨道的 sample 表和编码配置 |
| `CMP4Write` | 创建 MP4、写帧、结束文件和生成 `moov` |
| `CMP4Read_atom` | Atom 树节点及各类 Atom 解析器 |
| `CMP4Read_atom_trak` | 单轨道帧读取、sample 到 chunk 映射及 Seek |
| `CMP4Read` | 对外的 MP4 打开、信息查询、读取和定位接口 |
| `CMP4Repair` | 检测 `JCOK/JCOX/JCOR` 并重建异常文件索引 |

## 4. MP4 写入流程

### 4.1 初始化

典型调用顺序如下：

```cpp
CMP4Write writer;
writer.Open(path, flags);
writer.InitVideo(payloadType, CSize(width, height), codecConfig);
writer.InitAudio(audioType);
writer.WriteFrame(...);
writer.Close();
```

`InitVideo` 创建 `vide` 轨道，视频时间基准固定为 90000。是否为 H.264/H.265
由参数集配置判断：普通 SPS/PPS 字符串表示 H.264，带 `;HEVC` 的 VPS/SPS/PPS
字符串表示 H.265，空配置通常作为 MPEG-4 Visual 处理。MJPEG 使用 RTP 类型 26。

`InitAudio` 创建 `soun` 轨道，时间基准为 8000。支持 ULAW、ALAW 和 AMR-NB。

### 4.2 文件布局

第一次写帧时延迟生成文件头：

```text
ftyp
[JCOX]       仅恢复模式存在
mdat
  samples...
moov         Close 或 Repair 时生成
```

`moov` 中包含：

```text
moov
  mvhd
  trak
    tkhd
    mdia
      mdhd
      hdlr
      minf
        vmhd/smhd
        dinf/dref
        stbl
          stsd
          stts
          stss
          stsc
          stsz
          stco
```

### 4.3 Sample 表

- `stts`：连续 sample 的数量和 duration；
- `stss`：关键帧对应的 1-based sample 编号；
- `stsc`：chunk 从哪个 sample 描述开始以及每 chunk 的 sample 数量；
- `stsz`：固定 sample 大小或每个 sample 的独立大小；
- `stco`：每个 chunk 在文件中的绝对偏移。

当前写入器通常按每帧一个 chunk 建表。H.264/H.265 普通模式在每个 NAL sample
前写 4 字节大端长度，`stco` 指向长度字段，`stsz` 包含长度字段和 NAL 数据。

### 4.4 编码配置

- H.264 使用 `avc1/avcC`，保存 SPS、PPS、profile、compatibility、level 和
  4 字节 NAL 长度格式；
- H.265 使用 `hvc1/hvcC`，按 VPS、SPS、PPS 数组写入参数集；
- MPEG-4 Visual 使用 `mp4v/esds`，32 字节 VOL 模板中的宽高字段按位更新；
- MJPEG 使用 `mjpa` sample entry；
- AMR、ULAW、ALAW 分别使用 `samr`、`ulaw`、`alaw` sample entry。

## 5. 两种写入模式

### 5.1 可恢复模式

默认 `Open(path)` 使用 `MP4_FLAGS_JCOK`。这种模式为每个 sample 写入私有的
8 字节恢复头：

```cpp
struct tagMP4SampleHeader {
    uint8_t  trakid;
    uint24_t size;
    uint8_t  flags;
    uint24_t duration;
};
```

其中 `flags` 的 bit 0 表示视频关键帧。24 位字段按原 MIPS 小端位域布局落盘。
这些恢复头使断电后可以扫描 `mdat` 重建所有 sample 表。

该模式主要服务于设备录像及异常恢复。私有 sample header 会保留在 `mdat` 中，但
视频恢复头之后仍写入标准 4 字节 NAL 长度，`stco` 指向该标准长度字段；因此当前
实现的 JCOK 视频文件可同时由本库恢复器和 FFmpeg 读取。

### 5.2 标准 MP4 模式

需要第三方播放器兼容时使用：

```cpp
writer.Open(path, 0);
```

该模式不写 `JCOX` 和私有 sample header，生成的 H.264 MP4 可以由 FFmpeg
等标准工具解析。代价是异常断电后不能通过 `CMP4Repair` 恢复。

## 6. 时间戳和帧时长

视频输入时间戳使用 90000 Hz：

```text
duration = 当前 RTP 时间戳 - 上一个 RTP 时间戳
秒数 = duration 累加值 / 90000
```

首个视频 sample 没有前一个时间戳，原库使用 3600，即默认 25 fps。时间戳回绕
或异常倒退时也回退为 3600。

ULAW/ALAW 每字节代表一个 8000 Hz sample，因此 160 字节对应 20 ms；AMR-NB
每帧固定按 160 个时间单位，即 20 ms。

`PreClose` 会按原汇编行为追加一次末尾 duration。这个行为可能让标准工具根据
`stts` 推导出的时长或帧数比 `stsz` sample 数量多一个时间单元。为保持原库兼容，
当前实现保留该行为。对严格标准输出，可在库封装后用 FFmpeg 做无重编码容器规范化。

## 7. MP4 读取流程

`CMP4Read::Open` 的处理顺序是：

1. 检查文件非空；
2. 遍历顶层 Atom，验证每个 Atom 长度不越过文件末尾；
3. 确认存在 `moov`；
4. 递归建立 Atom 树；
5. 找到最多一条视频和一条音频轨道；
6. 从 `tkhd/mdhd/stsd` 填充媒体信息；
7. 未支持的音频 sample entry 保持无效，不参与联合 Seek。

视频读取通过 `stsc` 将 sample 索引映射为 chunk，再用 `stco` 定位 chunk，用
`stsz` 计算 sample 偏移及大小。缓冲区不足时返回所需的内部 sample 大小，且
`cbRead` 和 `duration` 保持为零。

`CMP4Read::Attach(IReadFile*)` 支持内存、网络或设备文件实现。Reader 不销毁外部
传入的 `IReadFile`，只负责销毁自己通过 `Open` 创建的 `CReadFile`。

## 8. Seek 原理

`Seek(duration)` 遍历 `stts`，将目标时间换算成 sample 索引，并按 sample duration
四舍五入到最近帧。视频目标使用视频轨道时间基准；支持的音频轨道会同步换算时间。

```cpp
reader.Seek(seconds * 90000);
reader.SeekToFrame(frameIndex);
reader.SeekToIFrame();
reader.SeekToPrevIFrame();
```

`SeekToIFrame` 从当前位置向后找关键帧，`SeekToPrevIFrame` 向前找前一个关键帧。
关键帧信息来自 `stss`；MJPEG 所有帧均视为关键帧。

## 9. 异常文件修复

### 9.1 状态

- `JCOK`：正常结束的可恢复录像；
- `JCOX`：录像异常中止，需要修复；
- `JCOR`：异常文件已经修复；
- `Unknown`：不是本库可恢复格式；
- `Fail`：打开失败。

### 9.2 JCOX 内容

`JCOX` 保存轨道数量和每条轨道的基本描述。视频描述包括轨道 ID、handler、
H.264/H.265 标识、宽高、时间基准和参数集；音频描述保存轨道 ID、handler 和类型。

### 9.3 修复步骤

`CMP4Repair::Repair` 只接受 `JCOX` 文件：

1. 从 `JCOX` 恢复轨道对象和编码参数；
2. 从 `mdat+8` 开始读取每个 8 字节 sample header；
3. 按 `trakid` 区分音视频；
4. 根据 `size` 检查 sample 是否完整；
5. 根据文件偏移重建 `stco`；
6. 根据 sample 大小重建 `stsz`；
7. 每帧一个 chunk，重建 `stsc`；
8. 根据 `duration` 重建 `stts`；
9. 根据关键帧 flag 重建 `stss`；
10. 遇到残缺 sample 或非法轨道 ID 时停止，丢弃不完整尾部；
11. 截断旧的残缺 `moov`，修正 `mdat` 大小并写入新 `moov`；
12. 将 `JCOX` 修改为 `JCOR`。

### 9.4 恢复流程速览

```text
打开文件
   |
   v
识别 JCOX、mdat、已有 moov 位置
   |
   v
读取 JCOX 轨道配置
   |
   v
从 mdat+8 循环读取：trakid / size / flags / duration
   |
   +--> sample 完整 ------> 记录位置、大小、时长、关键帧
   |
   +--> sample 越界 ------> 丢弃残缺尾帧并停止
   |
   v
生成 stco / stsz / stsc / stts / stss
   |
   v
截断旧 moov，修正 mdat 长度
   |
   v
写入新 moov，并将 JCOX 改为 JCOR
```

恢复器因此只需要可靠的顺序扫描，不需要重新解析 H.264/H.265 比特流来猜测帧边界。
帧边界、所属轨道和时长已经由录制阶段的私有 sample header 明确记录；编码参数则
由 `JCOX` 提供。

普通 FFmpeg MP4 没有 `JCOX` 和私有 sample header，因此不能使用该修复流程。

## 10. Base64 和位流

参数集通过 Base64 文本传入。解码器支持标准 `=` padding、忽略非 Base64 字符，
并可选择裁剪末尾零字节。

`CBitStream::Init(BYTE*, ...)` 只引用调用者缓冲区，不复制也不拥有它，因此
`WriteBit` 会直接修改调用者数据。`Init(hexString)` 才会分配并持有内部缓冲区。
`WriteBit` 的第一个参数是绝对 bit offset，不是当前流位置。

## 11. 测试体系

测试文件包括：

- `test_mp4.cpp`：H.264/ULAW 往返、扩展数据、Seek 和异常修复；
- `test_codecs.cpp`：MPEG-4/AMR、H.265、MJPEG/ALAW 和编解码配置；
- `test_edges.cpp`：非法文件、边界参数、小缓冲区和基础工具；
- `test_interfaces.cpp`：文件 Attach/Detach、内存文件和联合 Seek；
- `test_file.cpp`：对任意现有 MP4 做只读全帧验收；
- `repack_h264.cpp`：解析 Annex-B H.264 并调用本库重新封装。

构建和测试：

```bash
cd src
make
make check
make sanitize
```

真实文件验收：

```bash
make test_file
./test_file ../video.mp4
```

H.264 重封装：

```bash
make repack_h264
./repack_h264 input.h264 output.mp4 960 540 30
```

## 12. 已知边界

- 公开音频接口不支持 AAC；AAC 等未知音频轨道会被忽略，视频仍可读取和 Seek；
- 文件偏移和 Atom 长度主要沿用 32 位实现，超过 4 GiB 的文件没有完整保证；
- 恢复功能只适用于本库以 `MP4_FLAGS_JCOK` 写出的文件；
- 默认可恢复模式包含私有恢复头；视频 sample 保持标准长度前缀，音频 sample 的
  第三方兼容性取决于具体编码格式；
- 当前实现经过普通回归、ASan、UBSan、LeakSanitizer 和真实文件测试，但不能用
  有限测试证明所有 MIPS 私有分支逐指令等价。

## 13. 维护原则

修改重建代码时应遵循以下顺序：

1. 先核对原 MIPS 汇编和 DWARF 信息；
2. 区分原库刻意行为、原库缺陷和重建错误；
3. 为修复增加能复现问题的回归测试；
4. 同时运行 `make check` 和 `make sanitize`；
5. 涉及 MP4 Atom 时，再使用 `ffprobe` 和 FFmpeg 完整解码交叉验证。
