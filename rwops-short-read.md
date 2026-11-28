# SDL_image 对 SDL_IOStream 短读（short read）的处理分析

场景：素材包通过流接口（`SDL_IOStream`，旧称 RWops）喂给图片解码器，底层一次
`SDL_ReadIO` 返回的字节数可能少于请求量。短读有两种成因，语义完全不同：

- **暂时缺数据**：非阻塞流上数据尚未到达，`SDL_GetIOStatus()` 返回
  `SDL_IO_STATUS_NOT_READY`，稍后在**同一位置**重读即可继续；
- **真正到达文件尾**：`SDL_GetIOStatus()` 返回 `SDL_IO_STATUS_EOF`，
  再读也不会有更多数据。

`IMG_LoadTyped_IO` 的前置条件是流必须可寻址：进入时先执行
`SDL_SeekIO(src, 0, SDL_IO_SEEK_CUR)` 试探，失败则直接报
"Can't seek in this data source"（src/IMG.c:151）。这一前提决定了
"失败后回到原位置重试"是整套错误处理的设计基础。

## 1. 格式探测与像素解码对短读的处理对比

### 1.1 格式探测（`IMG_isXXX`）：不区分成因，一律返回 false，但恢复位置

所有探测函数遵循同一模式（以 `IMG_isPNG` 为例，src/IMG_png.c:42-65；
`IMG_isBMP` 在 src/IMG_bmp.c:99-118，`IMG_isAVIF` 在 src/IMG_avif.c:220）：

```c
start = SDL_TellIO(src);
is_PNG = false;
if (SDL_ReadIO(src, magic, sizeof(magic)) == sizeof(magic)) {
    /* 比较魔数 */
}
SDL_SeekIO(src, start, SDL_IO_SEEK_SET);   /* 无条件回到原位 */
return is_PNG;
```

- **暂时缺数据**：`SDL_ReadIO` 读不满魔数 → 返回 `false`。探测函数**不检查
  `SDL_GetIOStatus`**，暂时缺数据被误报为"不是这种格式"。
- **真正 EOF**：同样读不满 → 返回 `false`。
- 两种情况下返回值完全相同（`false`），且流位置都被恢复到进入时的
  `start`，因此调用方可以在数据就绪后用同一个流重新探测。

副作用：在 `IMG_LoadTyped_IO` 的探测循环里（src/IMG.c:185-204），一次暂时性
短读会让本可匹配的格式被跳过，循环走完后报 "Unsupported image format"
（src/IMG.c:209）——把瞬态条件误报成了格式不支持。但因为位置已恢复，
稍后整体重调 `IMG_LoadTyped_IO` 仍可成功。

### 1.2 像素解码：多数当作硬错误；两个例外方向相反

解码阶段各格式对短读的处理分三类：

**(a) 视为硬错误，恢复位置后返回 NULL（大多数格式）**

- TGA：每一处 `SDL_ReadIO` 都与期望长度比较，不满即 `goto error`
  （src/IMG_tga.c:284、305、310、320），error 分支 `SDL_SeekIO` 回 `start`
  并销毁已建 surface（src/IMG_tga.c:341-347）。
- ICO/CUR：像素读取短读 `goto done`，`was_error` 仍为 true，销毁 surface；
  流未关闭时 `SDL_SeekIO` 回 `start`（src/IMG_bmp.c:370、387、398、425、
  436，恢复位置在 src/IMG_bmp.c:692-695）。BMP 本体直接委托给 SDL 的
  `SDL_LoadBMP_IO`（src/IMG_bmp.c:169-172）。
- PNG（libpng 回调）：`png_read_data` 要求一次读满，否则 `png_error`
  longjmp 回 setjmp 点（src/IMG_libpng.c:322-328、386），外层
  `IMG_LoadPNG_LIBPNG` seek 回 `start_pos`、销毁 surface、返回 NULL
  （src/IMG_libpng.c:540-578）。

这一类的共同点：**不区分 NOT_READY 与 EOF**，两者都变成 `NULL` + 错误
字符串；但位置已恢复，调用方可以在原位置从头重试。

**(b) 区分 NOT_READY，给出可重试的独立结果（仅 AVIF）**

`ReadAVIFIO`（src/IMG_avif.c:257-286）是唯一检查 IO 状态的解码回调：

```c
out->size = SDL_ReadIO(context->src, context->data, size);
if (out->size == 0) {
    if (SDL_GetIOStatus(context->src) == SDL_IO_STATUS_NOT_READY) {
        return AVIF_RESULT_WAITING_ON_IO;   /* 暂时缺数据：可重试 */
    } else {
        return AVIF_RESULT_IO_ERROR;        /* EOF 或错误 */
    }
}
```

不过 `IMG_LoadAVIF_IO` 对 `avifDecoderParse` / `avifDecoderNextImage` 的
任何非 OK 结果（含 `AVIF_RESULT_WAITING_ON_IO`）都一律报错、seek 回
`start`、返回 NULL（src/IMG_avif.c:410-420、533-538）。也就是说在单次
加载 API 层面，"稍后再试"只体现为不同的错误文本，重试仍需调用方发起。

**(c) 把短读伪装成正常结束（JPEG，最危险）**

libjpeg 的 `fill_input_buffer` 回调（src/IMG_jpg.c:242-258）在
`SDL_ReadIO` 返回 0 时**插入伪造的 EOI 标记**：

```c
nbytes = SDL_ReadIO(src->ctx, src->buffer, INPUT_BUFFER_SIZE);
if (nbytes == 0) {
    /* Insert a fake EOI marker */
    src->buffer[0] = (Uint8) 0xFF;
    src->buffer[1] = (Uint8) JPEG_EOI;
    nbytes = 2;
}
```

这是 libjpeg 文档要求的"输入耗尽"处理方式，但它把 NOT_READY 下读到的
0 字节与真 EOF 混为一谈：暂时缺数据会让 libjpeg 认为图像正常结束，
`IMG_LoadJPG_IO` **返回成功**，调用方拿到的是一幅尾部残缺（未解码行为
灰色或上一行内容）的"完整"画面，且没有任何错误提示。

stb_image 路径（src/IMG_stb.c）介于 (a)(c) 之间：其 `eof` 回调正确地区分
了 EOF 与 NOT_READY（src/IMG_stb.c:70-74），但 stb 内部的
`stbi__refill_buffer` 在 read 返回 0 时注入一个 0 字节并停止从回调读数据
（src/stb_image.h:1737-1752），暂时性缺数据仍会被当成流结束，导致解码
失败或截断，只是不会谎报 EOF。

### 1.3 小结：各自返回什么

| 场景 | 格式探测 | TGA / ICO / PNG 解码 | JPEG 解码 | AVIF 解码 |
|---|---|---|---|---|
| 暂时缺数据 (NOT_READY) | `false`（位置已恢复） | `NULL` + 错误串（位置已恢复） | **可能返回残缺的"成功"画面** | 回调层 `AVIF_RESULT_WAITING_ON_IO`；API 层 `NULL`（位置已恢复） |
| 真正 EOF | `false`（位置已恢复） | `NULL` + 错误串（位置已恢复） | 返回截断画面（伪造 EOI） | 回调层 `AVIF_RESULT_IO_ERROR`；API 层 `NULL`（位置已恢复） |

关键结论：除 AVIF 的 I/O 回调外，**没有任何解码路径用 `SDL_GetIOStatus`
区分两种短读**；除 JPEG/stb 外，所有失败路径都把流位置恢复到进入点，
保证"全有或全无 + 可原位重试"。

## 2. 两条具体链路：调用方何时拿到完整画面、何时能原位重试

### 2.1 固定长度像素记录的格式：TGA（src/IMG_tga.c）

TGA 的像素区由定长记录组成：非 RLE 时每行固定 `w * bpp` 字节；RLE 时是
"1 字节包 header + 定长像素包"的序列。

读取与校验：

- 头部：`SDL_ReadIO(src, &hdr, sizeof(hdr)) != sizeof(hdr)` 即失败
  （src/IMG_tga.c:117）；
- 调色板：必须一次读满 `palsiz`（src/IMG_tga.c:209）；
- 非 RLE 像素：每行 `SDL_ReadIO(src, dst, w * bpp)` 必须正好读满
  （src/IMG_tga.c:320）；
- RLE 像素：包 header 读 1 字节、包数据读 `n * bpp` 或 `bpp` 字节，逐包
  校验（src/IMG_tga.c:284、305、310）。

任何一处短读（无论 NOT_READY 还是 EOF）都走同一条 error 路径
（src/IMG_tga.c:341-347）：

```c
error:
    SDL_SeekIO(src, start, SDL_IO_SEEK_SET);   /* 回到进入时的位置 */
    if (img) SDL_DestroySurface(img);
    SDL_SetError("%s", error);
    return NULL;
```

- **何时得到完整画面**：只有当头部、调色板、全部像素记录在读取期间始终
  能读满时。解码是全有或全无的——绝不返回部分解码的 surface。
- **何时能原位重试**：任何失败返回后，流位置都已恢复到 `start`，已建的
  surface 已销毁，无残留状态。调用方（例如包装素材包的自定义
  `SDL_IOStream`）可以等数据到达后用**同一个流**重新调用
  `IMG_LoadTGA_IO` 或 `IMG_Load_IO`。注意两点：
  1. 必须用 `closeio=false` 的形式持有流，否则失败后流已被关闭；
  2. 重试是**从头再来**，不是断点续传——TGA 解码器本身不保存进度，
     但因为每条像素记录定长且位置已复位，从头重试是安全的。

### 2.2 使用第三方解码回调的格式：PNG / libpng（src/IMG_libpng.c）

PNG 不自己读像素，而是把 `SDL_IOStream` 交给 libpng，由
`png_read_data` 回调喂数据（src/IMG_libpng.c:322-328）：

```c
static void png_read_data(png_structp png_ptr, png_bytep area, png_size_t size)
{
    SDL_IOStream *src = (SDL_IOStream *)lib.png_get_io_ptr(png_ptr);
    if (SDL_ReadIO(src, area, size) != size) {
        lib.png_error(png_ptr, "Failed to read all expected data ...");
    }
}
```

短读（不区分 NOT_READY 与 EOF）→ `png_error` → longjmp 回到
`LIBPNG_LoadPNG_IO_Internal` 里的 setjmp 点（src/IMG_libpng.c:386-393）
→ `vars->error = "Error during PNG read operation"` → 外层
`IMG_LoadPNG_LIBPNG` 销毁 png 结构、seek 回 `start_pos`、销毁半成品
surface、返回 NULL（src/IMG_libpng.c:540-578）。

- **何时得到完整画面**：只有当 libpng 从 `png_read_info` 到
  `png_read_end` 的全部数据需求都能被满足时。surface 在解码完成后才
  返回，中途任何短读都让整次解码作废——同样全有或全无。
- **何时能原位重试**：失败后流位置已恢复到 `start_pos`，可以立即或稍后
  用同一流重新调用 `IMG_LoadPNG_IO`。但与 TGA 不同，libpng 的解码状态
  （png_struct、已消费的 chunk）随 longjmp 被销毁，**无法续传**，重试
  必然是完整重解码。另外，回调里不查 `SDL_GetIOStatus`，所以错误文本
  无法告诉调用方是"暂时没数据"还是"文件真的截断了"——调用方需要自己
  在重试前查询流状态，或像 AVIF 的 `ReadAVIFIO` 那样在回调层区分。
  若需要真正的流式逐段供给（边下载边解码），应使用
  `IMG_AnimationDecoder` 体系（src/IMG_anim_decoder.c）而不是单次
  `IMG_Load_IO`。

## 3. 对"素材包流式喂数据"场景的建议

1. 重试安全：除 JPEG 外的格式失败后位置都已复位，可整体重试；务必以
   `closeio=false` 调用并自行管理流生命周期。
2. JPEG 风险：暂时性短读会被 `fill_input_buffer` 的伪 EOI 吞掉并返回
   "成功"的残缺图。喂 JPEG 流时应保证数据就绪后再调用，或自行校验
   结果（例如检查解码后图像尾部是否异常）。
3. 需要区分"稍后再试"与"真的结束"时，目前只有 AVIF 路径提供了
   `AVIF_RESULT_WAITING_ON_IO` 这一可重试信号；其他格式需要在
   `SDL_IOStream` 实现侧自行用 `SDL_GetIOStatus` 判断后再决定是否重试。
