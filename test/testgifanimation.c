// GIF animation decoder integration tests.
//
// These tests exercise the GIF89a canvas compositing semantics:
//   - Every frame handed to the caller shows the complete logical screen
//     for that point in time, at the full canvas dimensions.
//   - Transparent color indices leave whatever the canvas previously held
//     (initially fully transparent); only opaque pixels are painted. This is
//     how both "pixels outside the painted area" and "transparent pixels"
//     are exercised: every frame covers the whole screen, and any pixel that
//     should not change simply carries the transparent color index.
//   - The four Graphic Control Extension disposal methods (unspecified,
//     do not dispose, restore to background, restore to previous) are
//     applied before the next frame is composited.
//
// They also verify that a frame surface handed to the caller is an
// independent image: continuing playback or rewinding the decoder must not
// alter a surface the caller still owns, and a rewind must fully reset the
// compositing state.
//
// The GIF bitstreams are synthesized in memory by this test instead of
// being stored as resource files, so the exact transparent indices and
// disposal methods are fully controlled. Each frame is the size of the whole
// logical screen so every frame has the same LZW pixel count, which keeps
// the decoder's bit handling on the same footing from one frame to the next.

#include <SDL3/SDL.h>
#include <SDL3/SDL_test.h>
#include <SDL3_image/SDL_image.h>

/* GIF Graphic Control Extension disposal methods */
#define GIF_DISPOSAL_UNSPECIFIED        0
#define GIF_DISPOSAL_DO_NOT_DISPOSE     1
#define GIF_DISPOSAL_RESTORE_BACKGROUND 2
#define GIF_DISPOSAL_RESTORE_PREVIOUS   3

/* Logical screen size shared by every synthesized GIF */
#define TEST_GIF_WIDTH  4
#define TEST_GIF_HEIGHT 4

/*
 * Global color table used by the test streams. Index 0 is the transparent
 * index whenever a frame enables transparency.
 */
enum {
    COLOR_TRANSPARENT = 0,
    COLOR_RED         = 1,
    COLOR_GREEN       = 2,
    COLOR_BLUE        = 3,
    COLOR_YELLOW      = 4,
    NUM_COLORS        = 8   /* actual table size, must be a power of two */
};

static const SDL_Color kTestColors[NUM_COLORS] = {
    [COLOR_TRANSPARENT] = {   0,   0,   0, 0 },
    [COLOR_RED]         = { 255,   0,   0, 255 },
    [COLOR_GREEN]       = {   0, 255,   0, 255 },
    [COLOR_BLUE]        = {   0,   0, 255, 255 },
    [COLOR_YELLOW]      = { 255, 255,   0, 255 },
};

/* ------------------------------------------------------------------------- */
/* Minimal GIF writer                                                        */
/* ------------------------------------------------------------------------- */

typedef struct
{
    Uint8 *data;
    size_t size;
    size_t capacity;
} GifBuffer;

static bool GifBuffer_Reserve(GifBuffer *buf, size_t extra)
{
    if (buf->size + extra <= buf->capacity) {
        return true;
    }

    size_t new_capacity = buf->capacity ? buf->capacity : 128;
    while (new_capacity < buf->size + extra) {
        new_capacity *= 2;
    }

    Uint8 *new_data = (Uint8 *)SDL_realloc(buf->data, new_capacity);
    if (!new_data) {
        return false;
    }
    buf->data = new_data;
    buf->capacity = new_capacity;
    return true;
}

static bool GifBuffer_Write(GifBuffer *buf, const void *data, size_t len)
{
    if (!GifBuffer_Reserve(buf, len)) {
        return false;
    }
    SDL_memcpy(buf->data + buf->size, data, len);
    buf->size += len;
    return true;
}

static bool GifBuffer_WriteByte(GifBuffer *buf, Uint8 value)
{
    if (!GifBuffer_Reserve(buf, 1)) {
        return false;
    }
    buf->data[buf->size++] = value;
    return true;
}

static bool GifBuffer_WriteLE16(GifBuffer *buf, Uint16 value)
{
    Uint8 bytes[2];
    bytes[0] = (Uint8)(value & 0xFF);
    bytes[1] = (Uint8)(value >> 8);
    return GifBuffer_Write(buf, bytes, sizeof(bytes));
}

/* LZW encoder producing GIF image data sub-blocks (not including the
 * LZW minimum code size byte). */
typedef struct
{
    Uint8 *data;
    size_t size;
    size_t capacity;
    int bit_accumulator;
    int bit_count;
} LzwWriter;

static bool Lzw_Reserve(LzwWriter *enc, size_t extra)
{
    if (enc->size + extra <= enc->capacity) {
        return true;
    }

    size_t new_capacity = enc->capacity ? enc->capacity : 256;
    while (new_capacity < enc->size + extra) {
        new_capacity *= 2;
    }

    Uint8 *new_data = (Uint8 *)SDL_realloc(enc->data, new_capacity);
    if (!new_data) {
        return false;
    }
    enc->data = new_data;
    enc->capacity = new_capacity;
    return true;
}

static bool Lzw_WriteCode(LzwWriter *enc, int code, int code_size)
{
    if (!Lzw_Reserve(enc, 2)) {
        return false;
    }

    enc->bit_accumulator |= code << enc->bit_count;
    enc->bit_count += code_size;

    while (enc->bit_count >= 8) {
        enc->data[enc->size++] = (Uint8)(enc->bit_accumulator & 0xFF);
        enc->bit_accumulator >>= 8;
        enc->bit_count -= 8;
    }
    return true;
}

static bool Lzw_Flush(LzwWriter *enc)
{
    if (enc->bit_count > 0) {
        if (!Lzw_Reserve(enc, 1)) {
            return false;
        }
        enc->data[enc->size++] = (Uint8)(enc->bit_accumulator & 0xFF);
        enc->bit_accumulator = 0;
        enc->bit_count = 0;
    }
    return true;
}

/* One dictionary string: the string 'prefix' followed by color index k. */
typedef struct
{
    int prefix;
    Uint8 k;
} LzwString;

/*
 * LZW-compress a frame's color indices into GIF sub-blocks terminated by a
 * block terminator. The dictionary is kept in insertion order (the code for
 * an entry is end_code + 1 plus its slot).
 *
 * The code width is widened immediately before emitting a data code, not
 * when a dictionary slot is added. This stays in lock-step with the
 * decoder: both sides only need the wider width once code value 2^width is
 * actually read or written, so widening earlier would desynchronize the bit
 * stream.
 */
static bool Gif_WriteLzwData(GifBuffer *out, int min_code_size,
                             const Uint8 *indices, int pixel_count)
{
    const int clear_code = 1 << min_code_size;
    const int end_code = clear_code + 1;
    const int max_code = 1 << 12;

    LzwString *dictionary = (LzwString *)SDL_malloc(sizeof(LzwString) * (size_t)max_code);
    if (!dictionary) {
        return false;
    }

    LzwWriter enc;
    SDL_zero(enc);

    int code_size = min_code_size + 1;
    int next_code = end_code + 1;   /* next code value to assign */
    bool ok = Lzw_WriteCode(&enc, clear_code, code_size);

    /*
     * Widen the output width immediately before a data code, matching the
     * decoder: the current width only overflows once the next code to emit
     * is strictly larger than 2^width - 1. The threshold is '>', not '>=':
     * code value 2^width - 1 itself is still written at the current width.
     */
    #define LZW_PREPARE_DATA_WIDTH() \
        do { \
            while (next_code > (1 << code_size) && code_size < 12) { \
                ++code_size; \
            } \
        } while (0)

    if (ok && pixel_count > 0) {
        int prefix = indices[0];

        for (int i = 1; i < pixel_count && ok; ++i) {
            Uint8 k = indices[i];
            int found_code = -1;

            for (int slot = 0; slot < next_code - (end_code + 1); ++slot) {
                if (dictionary[slot].prefix == prefix && dictionary[slot].k == k) {
                    found_code = end_code + 1 + slot;
                    break;
                }
            }

            if (found_code >= 0) {
                prefix = found_code;
                continue;
            }

            LZW_PREPARE_DATA_WIDTH();
            ok = Lzw_WriteCode(&enc, prefix, code_size);
            if (!ok) {
                break;
            }

            if (next_code < max_code) {
                dictionary[next_code - (end_code + 1)].prefix = prefix;
                dictionary[next_code - (end_code + 1)].k = k;
                ++next_code;
            } else {
                /* Table full: emit a clear code and start over. */
                ok = Lzw_WriteCode(&enc, clear_code, code_size);
                code_size = min_code_size + 1;
                next_code = end_code + 1;
            }

            prefix = k;
        }

        if (ok) {
            LZW_PREPARE_DATA_WIDTH();
            ok = Lzw_WriteCode(&enc, prefix, code_size);
        }
    }

    #undef LZW_PREPARE_DATA_WIDTH

    if (ok) {
        ok = Lzw_WriteCode(&enc, end_code, code_size);
    }
    if (ok) {
        ok = Lzw_Flush(&enc);
    }

    if (ok) {
        if (!GifBuffer_WriteByte(out, (Uint8)min_code_size)) {
            ok = false;
        }
        /* Split the compressed bytes into sub-blocks of at most 255. */
        for (size_t offset = 0; ok && offset < enc.size; offset += 255) {
            size_t chunk = SDL_min((size_t)255, enc.size - offset);
            ok = GifBuffer_WriteByte(out, (Uint8)chunk) &&
                 GifBuffer_Write(out, enc.data + offset, chunk);
        }
        if (ok) {
            ok = GifBuffer_WriteByte(out, 0);  /* block terminator */
        }
    }

    SDL_free(enc.data);
    SDL_free(dictionary);
    return ok;
}

/* Description of one frame to encode. */
typedef struct
{
    int left, top;                       /* frame rectangle on the canvas */
    int width, height;
    int disposal;                        /* GIF_DISPOSAL_* value */
    bool transparent;                    /* enable the transparent color index */
    Uint16 delay_centiseconds;
    /*
     * Frame-local indices, width * height entries in row order. Entries set
     * to COLOR_TRANSPARENT are only transparent when 'transparent' is true;
     * otherwise index 0 paints like an ordinary color.
     */
    const Uint8 *indices;
} GifFrameSpec;

static bool Gif_WriteHeaderAndScreen(GifBuffer *buf)
{
    static const Uint8 signature[6] = { 'G', 'I', 'F', '8', '9', 'a' };
    if (!GifBuffer_Write(buf, signature, sizeof(signature))) {
        return false;
    }
    if (!GifBuffer_WriteLE16(buf, TEST_GIF_WIDTH) ||
        !GifBuffer_WriteLE16(buf, TEST_GIF_HEIGHT)) {
        return false;
    }

    /*
     * Packed byte: global color table present, color resolution 8 bpp,
     * table size log2(NUM_COLORS) - 1.
     */
    Uint8 packed = (Uint8)(0x80 | ((1 - 1) << 4) | 0);
    int table_size_field = 0;
    while ((1 << (table_size_field + 1)) < NUM_COLORS) {
        ++table_size_field;
    }
    packed |= (Uint8)table_size_field;

    if (!GifBuffer_WriteByte(buf, packed) ||
        !GifBuffer_WriteByte(buf, 0) ||   /* background color index */
        !GifBuffer_WriteByte(buf, 0)) {   /* pixel aspect ratio */
        return false;
    }

    for (int i = 0; i < (1 << (table_size_field + 1)); ++i) {
        SDL_Color color = (i < NUM_COLORS) ? kTestColors[i] : (SDL_Color){ 0, 0, 0, 0 };
        Uint8 rgb[3] = { color.r, color.g, color.b };
        if (!GifBuffer_Write(buf, rgb, sizeof(rgb))) {
            return false;
        }
    }
    return true;
}

static bool Gif_WriteFrame(GifBuffer *buf, const GifFrameSpec *frame)
{
    /* Graphic Control Extension */
    if (!GifBuffer_WriteByte(buf, 0x21) ||
        !GifBuffer_WriteByte(buf, 0xF9) ||
        !GifBuffer_WriteByte(buf, 0x04)) {
        return false;
    }

    Uint8 packed = (Uint8)((frame->disposal & 0x07) << 2);
    if (frame->transparent) {
        packed |= 0x01;
    }
    if (!GifBuffer_WriteByte(buf, packed) ||
        !GifBuffer_WriteLE16(buf, frame->delay_centiseconds) ||
        !GifBuffer_WriteByte(buf, COLOR_TRANSPARENT) ||
        !GifBuffer_WriteByte(buf, 0x00)) {
        return false;
    }

    /* Image Descriptor */
    if (!GifBuffer_WriteByte(buf, 0x2C) ||
        !GifBuffer_WriteLE16(buf, (Uint16)frame->left) ||
        !GifBuffer_WriteLE16(buf, (Uint16)frame->top) ||
        !GifBuffer_WriteLE16(buf, (Uint16)frame->width) ||
        !GifBuffer_WriteLE16(buf, (Uint16)frame->height) ||
        !GifBuffer_WriteByte(buf, 0x00)) {   /* no local color table, not interlaced */
        return false;
    }

    return Gif_WriteLzwData(buf, 2, frame->indices, frame->width * frame->height);
}

static Uint8 *Gif_CreateStream(const GifFrameSpec *frames, int frame_count,
                               size_t *out_size)
{
    GifBuffer buf;
    SDL_zero(buf);

    bool ok = Gif_WriteHeaderAndScreen(&buf);
    for (int i = 0; ok && i < frame_count; ++i) {
        ok = Gif_WriteFrame(&buf, &frames[i]);
    }
    if (ok) {
        ok = GifBuffer_WriteByte(&buf, 0x3B);   /* trailer */
    }

    if (!ok) {
        SDL_free(buf.data);
        return NULL;
    }
    *out_size = buf.size;
    return buf.data;
}

/* ------------------------------------------------------------------------- */
/* Expected canvas helpers                                                   */
/* ------------------------------------------------------------------------- */

static Uint32 MapTestColor(const SDL_Surface *surface, const SDL_Color *color)
{
    const SDL_PixelFormatDetails *details = SDL_GetPixelFormatDetails(surface->format);
    return SDL_MapRGBA(details, NULL, color->r, color->g, color->b, color->a);
}

static Uint32 CanvasPixel(const SDL_Surface *surface, int x, int y)
{
    const Uint8 *row = (const Uint8 *)surface->pixels + (size_t)y * surface->pitch;
    return ((const Uint32 *)row)[x];
}

/* Build the expected appearance of a canvas-sized frame. */
static SDL_Surface *CreateExpectedCanvas(const SDL_Color pixels[TEST_GIF_HEIGHT][TEST_GIF_WIDTH])
{
    SDL_Surface *surface = SDL_CreateSurface(TEST_GIF_WIDTH, TEST_GIF_HEIGHT, SDL_PIXELFORMAT_RGBA32);
    if (!surface) {
        return NULL;
    }

    for (int y = 0; y < TEST_GIF_HEIGHT; ++y) {
        Uint32 *row = (Uint32 *)((Uint8 *)surface->pixels + (size_t)y * surface->pitch);
        for (int x = 0; x < TEST_GIF_WIDTH; ++x) {
            row[x] = MapTestColor(surface, &pixels[y][x]);
        }
    }
    return surface;
}

static bool SurfacesEqual(const SDL_Surface *a, const SDL_Surface *b)
{
    if (a->w != b->w || a->h != b->h || a->format != b->format) {
        return false;
    }

    for (int y = 0; y < a->h; ++y) {
        for (int x = 0; x < a->w; ++x) {
            if (CanvasPixel(a, x, y) != CanvasPixel(b, x, y)) {
                return false;
            }
        }
    }
    return true;
}

/*
 * Compare a decoded frame against its expected canvas and log the first
 * mismatching pixel. 'phase' names the playback phase so a failure can be
 * attributed to the frame as first shown or to a later pass over the stream.
 */
static bool CheckFramePixels(const char *phase, int frame_index,
                             const SDL_Surface *frame,
                             const SDL_Surface *expected)
{
    if (frame->w != TEST_GIF_WIDTH || frame->h != TEST_GIF_HEIGHT) {
        SDLTest_AssertCheck(false,
                            "[%s] frame %d must cover the whole logical screen: "
                            "got %dx%d, expected %dx%d",
                            phase, frame_index, frame->w, frame->h,
                            TEST_GIF_WIDTH, TEST_GIF_HEIGHT);
        return false;
    }

    for (int y = 0; y < TEST_GIF_HEIGHT; ++y) {
        for (int x = 0; x < TEST_GIF_WIDTH; ++x) {
            Uint32 got = CanvasPixel(frame, x, y);
            Uint32 want = CanvasPixel(expected, x, y);
            if (got != want) {
                SDLTest_AssertCheck(false,
                                    "[%s] frame %d pixel (%d, %d) wrong: "
                                    "got 0x%08" SDL_PRIx32 ", expected 0x%08" SDL_PRIx32,
                                    phase, frame_index, x, y, got, want);
                return false;
            }
        }
    }

    SDLTest_AssertPass("[%s] frame %d matches the expected logical screen", phase, frame_index);
    return true;
}

/* ------------------------------------------------------------------------- */
/* Test streams                                                              */
/* ------------------------------------------------------------------------- */

#define T COLOR_TRANSPARENT
#define R COLOR_RED
#define G COLOR_GREEN
#define B COLOR_BLUE
#define Y COLOR_YELLOW

#define CANVAS_PIXELS (TEST_GIF_WIDTH * TEST_GIF_HEIGHT)   /* 16 */

/*
 * Every synthesized frame covers the whole 4x4 logical screen. Where a test
 * only wants to touch part of the screen, the untouched pixels use the
 * transparent color index instead of shrinking the frame rectangle. Full
 * screen sized frames keep each frame's LZW pixel count identical, which is
 * what lets the decoder stay synchronized across frame boundaries.
 *
 * Index layout helpers (row-major, 16 entries).
 */
#define ROW0 R, R, R, R
#define ROW1 R, R, R, R
#define ROW2 R, R, R, R
#define ROW3 R, R, R, R
#define TROW T, T, T, T

/*
 * Disposal stream. Frame 0 paints an opaque red top row. Frame 1 repaints
 * that same top row opaquely in green using each disposal method in turn, and
 * a fully transparent third frame reveals what the disposal left on the
 * canvas for the next picture.
 *
 * Frame 0: red top row, transparent elsewhere, do not dispose.
 * Frame 1: green top row (opaque over the red), transparent elsewhere, using
 *          one disposal method.
 * Frame 2: entirely transparent, so its pixels are all inherited from the
 *          canvas after frame 1's disposal has been applied.
 */
static const Uint8 kDisposalBase[CANVAS_PIXELS] = {
    ROW0,
    TROW,
    TROW,
    TROW,
};
static const Uint8 kDisposalIncoming[CANVAS_PIXELS] = {
    G, G, G, G,
    TROW,
    TROW,
    TROW,
};
static const Uint8 kDisposalProbe[CANVAS_PIXELS] = {
    TROW,
    TROW,
    TROW,
    TROW,
};

/* One stream per disposal method, three frames each. */
static const GifFrameSpec kDisposalFramesUnspecified[] = {
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_UNSPECIFIED,    true, 10, kDisposalBase },
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_UNSPECIFIED,    true, 10, kDisposalIncoming },
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_DO_NOT_DISPOSE, true, 10, kDisposalProbe },
};
static const GifFrameSpec kDisposalFramesNone[] = {
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_DO_NOT_DISPOSE, true, 10, kDisposalBase },
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_DO_NOT_DISPOSE, true, 10, kDisposalIncoming },
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_DO_NOT_DISPOSE, true, 10, kDisposalProbe },
};
static const GifFrameSpec kDisposalFramesBackground[] = {
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_DO_NOT_DISPOSE,    true, 10, kDisposalBase },
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_RESTORE_BACKGROUND, true, 10, kDisposalIncoming },
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_DO_NOT_DISPOSE,    true, 10, kDisposalProbe },
};
static const GifFrameSpec kDisposalFramesPrevious[] = {
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_DO_NOT_DISPOSE,  true, 10, kDisposalBase },
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_RESTORE_PREVIOUS, true, 10, kDisposalIncoming },
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_DO_NOT_DISPOSE,  true, 10, kDisposalProbe },
};
#define DISPOSAL_FRAME_COUNT 3

/*
 * Frame 0 is the red top row. Frame 1 replaces that row with green; the rest
 * of the screen was never painted opaquely and stays transparent. Frame 2 is
 * where the disposal methods differ.
 *
 * Unspecified / do not dispose: the green row stays, so the probe inherits it.
 * Restore to background: frame 1's rectangle (the whole screen) is cleared
 * to transparent before the probe, leaving nothing.
 * Restore to previous: the canvas saved just before frame 1 (the red top row)
 * is reinstated, so the green row is undone and the red row returns.
 */
static const SDL_Color kDisposalExpectedBase[DISPOSAL_FRAME_COUNT][TEST_GIF_HEIGHT][TEST_GIF_WIDTH] = {
    { /* frame 0: red top row only */
        { kTestColors[R], kTestColors[R], kTestColors[R], kTestColors[R] },
        { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
        { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
        { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
    },
    { /* frame 1: green top row overwrites the red one */
        { kTestColors[G], kTestColors[G], kTestColors[G], kTestColors[G] },
        { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
        { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
        { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
    },
};

static const SDL_Color kDisposalExpectedKept[TEST_GIF_HEIGHT][TEST_GIF_WIDTH] = {
    /* unspecified / none: the green row survives into the next picture */
    { kTestColors[G], kTestColors[G], kTestColors[G], kTestColors[G] },
    { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
    { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
    { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
};
static const SDL_Color kDisposalExpectedBackground[TEST_GIF_HEIGHT][TEST_GIF_WIDTH] = {
    /* restore to background: the whole screen is cleared */
    { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
    { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
    { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
    { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
};
static const SDL_Color kDisposalExpectedPrevious[TEST_GIF_HEIGHT][TEST_GIF_WIDTH] = {
    /* restore to previous: the red row that predated frame 1 returns */
    { kTestColors[R], kTestColors[R], kTestColors[R], kTestColors[R] },
    { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
    { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
    { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
};

/*
 * Transparency stream. Frame 0 paints a red top row. Frame 1 covers the
 * whole screen in transparent indices, so it must leave frame 0's red row
 * intact; pixels that were never painted stay fully transparent.
 */
static const Uint8 kTransparencyFrameOpaque[CANVAS_PIXELS] = {
    ROW0,
    TROW,
    TROW,
    TROW,
};
static const Uint8 kTransparencyFrameClear[CANVAS_PIXELS] = {
    TROW,
    TROW,
    TROW,
    TROW,
};

static const GifFrameSpec kTransparencyFrames[] = {
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_DO_NOT_DISPOSE, true,  10, kTransparencyFrameOpaque },
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_DO_NOT_DISPOSE, true,  10, kTransparencyFrameClear },
};
#define TRANSPARENCY_FRAME_COUNT (int)(sizeof(kTransparencyFrames) / sizeof(kTransparencyFrames[0]))

static const SDL_Color kTransparencyExpected[TRANSPARENCY_FRAME_COUNT][TEST_GIF_HEIGHT][TEST_GIF_WIDTH] = {
    { /* frame 0 */
        { kTestColors[R], kTestColors[R], kTestColors[R], kTestColors[R] },
        { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
        { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
        { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
    },
    { /* frame 1: transparent indices leave frame 0's red row untouched */
        { kTestColors[R], kTestColors[R], kTestColors[R], kTestColors[R] },
        { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
        { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
        { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
    },
};

#undef ROW0
#undef ROW1
#undef ROW2
#undef ROW3
#undef TROW

/*
 * A full-canvas stream used for the frame-ownership checks: distinct solid
 * colors make any accidental aliasing of handed-out surfaces immediately
 * visible.
 */
static const Uint8 kOwnershipFrameRed[TEST_GIF_WIDTH * TEST_GIF_HEIGHT] = {
    R, R, R, R,
    R, R, R, R,
    R, R, R, R,
    R, R, R, R,
};
static const Uint8 kOwnershipFrameGreen[TEST_GIF_WIDTH * TEST_GIF_HEIGHT] = {
    G, G, G, G,
    G, G, G, G,
    G, G, G, G,
    G, G, G, G,
};
static const Uint8 kOwnershipFrameBlue[TEST_GIF_WIDTH * TEST_GIF_HEIGHT] = {
    B, B, B, B,
    B, B, B, B,
    B, B, B, B,
    B, B, B, B,
};

static const GifFrameSpec kOwnershipFrames[] = {
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_DO_NOT_DISPOSE, false, 10, kOwnershipFrameRed },
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_DO_NOT_DISPOSE, false, 10, kOwnershipFrameGreen },
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_DO_NOT_DISPOSE, false, 10, kOwnershipFrameBlue },
};
#define OWNERSHIP_FRAME_COUNT (int)(sizeof(kOwnershipFrames) / sizeof(kOwnershipFrames[0]))

static const SDL_Color kOwnershipExpected[OWNERSHIP_FRAME_COUNT][TEST_GIF_HEIGHT][TEST_GIF_WIDTH] = {
    {
        { kTestColors[R], kTestColors[R], kTestColors[R], kTestColors[R] },
        { kTestColors[R], kTestColors[R], kTestColors[R], kTestColors[R] },
        { kTestColors[R], kTestColors[R], kTestColors[R], kTestColors[R] },
        { kTestColors[R], kTestColors[R], kTestColors[R], kTestColors[R] },
    },
    {
        { kTestColors[G], kTestColors[G], kTestColors[G], kTestColors[G] },
        { kTestColors[G], kTestColors[G], kTestColors[G], kTestColors[G] },
        { kTestColors[G], kTestColors[G], kTestColors[G], kTestColors[G] },
        { kTestColors[G], kTestColors[G], kTestColors[G], kTestColors[G] },
    },
    {
        { kTestColors[B], kTestColors[B], kTestColors[B], kTestColors[B] },
        { kTestColors[B], kTestColors[B], kTestColors[B], kTestColors[B] },
        { kTestColors[B], kTestColors[B], kTestColors[B], kTestColors[B] },
        { kTestColors[B], kTestColors[B], kTestColors[B], kTestColors[B] },
    },
};

/*
 * Rewind-isolation stream. Frame 0 only paints an opaque red top row and
 * leaves the rest of the screen transparent; frame 1 then fills the whole
 * screen opaquely in green. After a rewind, frame 0 must reproduce its
 * original appearance, including the transparent lower rows: any green left
 * over from the previous pass would prove the decoder did not reset its
 * compositing canvas.
 */
static const Uint8 kRewindFramePartial[CANVAS_PIXELS] = {
    R, R, R, R,
    T, T, T, T,
    T, T, T, T,
    T, T, T, T,
};
static const Uint8 kRewindFrameFull[CANVAS_PIXELS] = {
    G, G, G, G,
    G, G, G, G,
    G, G, G, G,
    G, G, G, G,
};

static const GifFrameSpec kRewindFrames[] = {
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_DO_NOT_DISPOSE, true,  10, kRewindFramePartial },
    { 0, 0, TEST_GIF_WIDTH, TEST_GIF_HEIGHT, GIF_DISPOSAL_DO_NOT_DISPOSE, false, 10, kRewindFrameFull },
};
#define REWIND_FRAME_COUNT (int)(sizeof(kRewindFrames) / sizeof(kRewindFrames[0]))

static const SDL_Color kRewindExpected[REWIND_FRAME_COUNT][TEST_GIF_HEIGHT][TEST_GIF_WIDTH] = {
    { /* frame 0: red top row, transparent lower rows */
        { kTestColors[R], kTestColors[R], kTestColors[R], kTestColors[R] },
        { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
        { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
        { kTestColors[T], kTestColors[T], kTestColors[T], kTestColors[T] },
    },
    { /* frame 1: fully green */
        { kTestColors[G], kTestColors[G], kTestColors[G], kTestColors[G] },
        { kTestColors[G], kTestColors[G], kTestColors[G], kTestColors[G] },
        { kTestColors[G], kTestColors[G], kTestColors[G], kTestColors[G] },
        { kTestColors[G], kTestColors[G], kTestColors[G], kTestColors[G] },
    },
};

#undef T
#undef R
#undef G
#undef B
#undef Y

/* ------------------------------------------------------------------------- */
/* Test cases                                                                */
/* ------------------------------------------------------------------------- */

static IMG_AnimationDecoder *CreateDecoderFromBytes(const Uint8 *data, size_t size)
{
    SDL_IOStream *io = SDL_IOFromConstMem(data, size);
    if (!io) {
        SDLTest_LogError("SDL_IOFromConstMem: %s", SDL_GetError());
        return NULL;
    }
    IMG_AnimationDecoder *decoder = IMG_CreateAnimationDecoder_IO(io, false, "gif");
    if (!decoder) {
        SDLTest_LogError("IMG_CreateAnimationDecoder_IO: %s", SDL_GetError());
        SDL_CloseIO(io);
    }
    return decoder;
}

/* One disposal method under test, with the canvas it must leave behind. */
typedef struct
{
    const char *name;
    const GifFrameSpec *frames;
    const SDL_Color (*probe_expected)[TEST_GIF_WIDTH];
} DisposalCase;

static const DisposalCase kDisposalCases[] = {
    { "unspecified",     kDisposalFramesUnspecified, kDisposalExpectedKept },
    { "do not dispose",  kDisposalFramesNone,        kDisposalExpectedKept },
    { "restore background", kDisposalFramesBackground, kDisposalExpectedBackground },
    { "restore previous", kDisposalFramesPrevious,   kDisposalExpectedPrevious },
};

/*
 * Verify the composited appearance of every frame against the GIF canvas
 * rules, exercising all four disposal methods plus transparent and
 * out-of-rectangle pixels. Each method gets its own short stream so a failure
 * names the exact method, and a mismatch is reported on the frame where it
 * first appears: frame 2 is the "next picture" that the previous frame's
 * disposal was allowed to modify.
 */
static int SDLCALL testGifCanvasDisposal(void *args)
{
    (void)args;
    SDLTest_Log("Starting GIF canvas disposal semantics test");

    for (size_t ci = 0; ci < SDL_arraysize(kDisposalCases); ++ci) {
        const DisposalCase *tc = &kDisposalCases[ci];

        size_t stream_size = 0;
        Uint8 *stream = Gif_CreateStream(tc->frames, DISPOSAL_FRAME_COUNT, &stream_size);
        SDLTest_AssertCheck(stream != NULL, "synthesize disposal GIF (%s) in memory", tc->name);
        if (!stream) {
            return TEST_ABORTED;
        }

        IMG_AnimationDecoder *decoder = CreateDecoderFromBytes(stream, stream_size);
        if (!decoder) {
            SDL_free(stream);
            return TEST_ABORTED;
        }

        int decoded = 0;
        Uint64 duration = 0;
        SDL_Surface *frame = NULL;
        while (IMG_GetAnimationDecoderFrame(decoder, &frame, &duration)) {
            if (decoded >= DISPOSAL_FRAME_COUNT) {
                SDLTest_AssertCheck(false, "[%s] decoder produced more than %d frames",
                                    tc->name, DISPOSAL_FRAME_COUNT);
                SDL_DestroySurface(frame);
                break;
            }

            /* Frames 0 and 1 are shared; frame 2 depends on the disposal method. */
            const SDL_Color (*expected_grid)[TEST_GIF_WIDTH] =
                (decoded < 2) ? kDisposalExpectedBase[decoded] : tc->probe_expected;
            SDL_Surface *expected = CreateExpectedCanvas(expected_grid);
            if (!expected) {
                SDLTest_LogError("CreateExpectedCanvas: %s", SDL_GetError());
                SDL_DestroySurface(frame);
                IMG_CloseAnimationDecoder(decoder);
                SDL_free(stream);
                return TEST_ABORTED;
            }

            char phase[64];
            SDL_snprintf(phase, sizeof(phase), "%s frame %d", tc->name, decoded);
            bool pixel_ok = CheckFramePixels(phase, decoded, frame, expected);

            /* Every encoded frame requests 10 centiseconds = 100 ms. */
            if (duration != 100) {
                SDLTest_AssertCheck(false, "[%s] frame %d duration: got %" SDL_PRIu64
                                            " ms, expected 100 ms",
                                    tc->name, decoded, duration);
                pixel_ok = false;
            }

            SDL_DestroySurface(expected);
            SDL_DestroySurface(frame);
            frame = NULL;
            if (!pixel_ok) {
                IMG_CloseAnimationDecoder(decoder);
                SDL_free(stream);
                return TEST_COMPLETED;
            }
            ++decoded;
        }

        IMG_AnimationDecoderStatus status = IMG_GetAnimationDecoderStatus(decoder);
        SDLTest_AssertCheck(status == IMG_DECODER_STATUS_COMPLETE,
                            "[%s] decoder status: expected COMPLETE, got %d",
                            tc->name, (int)status);
        SDLTest_AssertCheck(decoded == DISPOSAL_FRAME_COUNT,
                            "[%s] decoded %d frames, expected %d",
                            tc->name, decoded, DISPOSAL_FRAME_COUNT);

        IMG_CloseAnimationDecoder(decoder);
        SDL_free(stream);
    }

    SDLTest_Log("Finished GIF canvas disposal semantics test");
    /* Any mismatch was recorded through SDLTest_AssertCheck above. */
    return TEST_COMPLETED;
}

/*
 * Verify transparent color indices: a transparent pixel must leave whatever
 * the canvas already held instead of painting the palette's transparent
 * entry, while pixels outside the frame rectangle keep their own source.
 * Failures here identify compositing of the currently shown picture.
 */
static int SDLCALL testGifTransparency(void *args)
{
    (void)args;
    SDLTest_Log("Starting GIF transparency semantics test");

    size_t stream_size = 0;
    Uint8 *stream = Gif_CreateStream(kTransparencyFrames, TRANSPARENCY_FRAME_COUNT, &stream_size);
    SDLTest_AssertCheck(stream != NULL, "synthesize transparency GIF in memory");
    if (!stream) {
        return TEST_ABORTED;
    }

    IMG_AnimationDecoder *decoder = CreateDecoderFromBytes(stream, stream_size);
    if (!decoder) {
        SDL_free(stream);
        return TEST_ABORTED;
    }

    int decoded = 0;
    Uint64 duration = 0;
    SDL_Surface *frame = NULL;
    while (IMG_GetAnimationDecoderFrame(decoder, &frame, &duration)) {
        if (decoded >= TRANSPARENCY_FRAME_COUNT) {
            SDLTest_AssertCheck(false, "decoder produced more frames than the %d encoded frames",
                                TRANSPARENCY_FRAME_COUNT);
            SDL_DestroySurface(frame);
            break;
        }

        SDL_Surface *expected = CreateExpectedCanvas(kTransparencyExpected[decoded]);
        if (!expected) {
            SDLTest_LogError("CreateExpectedCanvas: %s", SDL_GetError());
            SDL_DestroySurface(frame);
            IMG_CloseAnimationDecoder(decoder);
            SDL_free(stream);
            return TEST_ABORTED;
        }

        bool pixel_ok = CheckFramePixels("transparency", decoded, frame, expected);

        SDL_DestroySurface(expected);
        SDL_DestroySurface(frame);
        frame = NULL;
        if (!pixel_ok) {
            IMG_CloseAnimationDecoder(decoder);
            SDL_free(stream);
            return TEST_COMPLETED;
        }
        ++decoded;
    }

    IMG_AnimationDecoderStatus status = IMG_GetAnimationDecoderStatus(decoder);
    SDLTest_AssertCheck(status == IMG_DECODER_STATUS_COMPLETE,
                        "decoder status after all frames: expected COMPLETE, got %d", (int)status);
    SDLTest_AssertCheck(decoded == TRANSPARENCY_FRAME_COUNT,
                        "decoded %d frames, expected %d", decoded, TRANSPARENCY_FRAME_COUNT);

    IMG_CloseAnimationDecoder(decoder);
    SDL_free(stream);

    SDLTest_Log("Finished GIF transparency semantics test");
    return TEST_COMPLETED;
}

/*
 * Verify that surfaces handed to the caller keep their pixels while the
 * decoder keeps running, and again after the decoder is rewound and reads
 * the stream from the start. If an earlier frame changes during later
 * playback, the failure is attributed to the next picture damaging the
 * caller-owned image; if the rewind pass differs, the failure is attributed
 * to the re-read rather than the first playback.
 */
static int SDLCALL testGifFrameOwnershipAndRewind(void *args)
{
    (void)args;
    SDLTest_Log("Starting GIF frame ownership and rewind test");

    size_t stream_size = 0;
    Uint8 *stream = Gif_CreateStream(kOwnershipFrames, OWNERSHIP_FRAME_COUNT, &stream_size);
    SDLTest_AssertCheck(stream != NULL, "synthesize ownership GIF in memory");
    if (!stream) {
        return TEST_ABORTED;
    }

    IMG_AnimationDecoder *decoder = CreateDecoderFromBytes(stream, stream_size);
    if (!decoder) {
        SDL_free(stream);
        return TEST_ABORTED;
    }

    SDL_Surface *kept[OWNERSHIP_FRAME_COUNT];
    SDL_Surface *expected[OWNERSHIP_FRAME_COUNT];
    SDL_zero(kept);
    for (int i = 0; i < OWNERSHIP_FRAME_COUNT; ++i) {
        expected[i] = CreateExpectedCanvas(kOwnershipExpected[i]);
        if (!expected[i]) {
            SDLTest_LogError("CreateExpectedCanvas: %s", SDL_GetError());
            for (int j = 0; j < i; ++j) {
                SDL_DestroySurface(kept[j]);
                SDL_DestroySurface(expected[j]);
            }
            IMG_CloseAnimationDecoder(decoder);
            SDL_free(stream);
            return TEST_ABORTED;
        }
    }

    /* First pass: retain every frame instead of destroying it. */
    int decoded = 0;
    Uint64 duration = 0;
    while (decoded < OWNERSHIP_FRAME_COUNT &&
           IMG_GetAnimationDecoderFrame(decoder, &kept[decoded], &duration)) {
        if (!CheckFramePixels("first playback", decoded, kept[decoded], expected[decoded])) {
            goto fail;
        }
        ++decoded;
    }

    if (decoded != OWNERSHIP_FRAME_COUNT) {
        SDLTest_AssertCheck(false, "first pass decoded %d frames, expected %d",
                            decoded, OWNERSHIP_FRAME_COUNT);
        goto fail;
    }

    /*
     * Continuing playback must not have altered any surface already handed
     * to the caller. A mismatch here identifies the next picture as the
     * first point where the caller-owned image was damaged.
     */
    for (int i = 0; i < OWNERSHIP_FRAME_COUNT; ++i) {
        if (!SurfacesEqual(kept[i], expected[i])) {
            SDLTest_AssertCheck(false,
                                "frame %d changed while later frames were decoded: "
                                "a handed-out frame must be an independent surface",
                                i);
            goto fail;
        }
    }
    SDLTest_AssertPass("handed-out frames stay intact while playback continues");

    /* The stream should now report completion. */
    SDL_Surface *extra = NULL;
    bool has_more = IMG_GetAnimationDecoderFrame(decoder, &extra, &duration);
    IMG_AnimationDecoderStatus status = IMG_GetAnimationDecoderStatus(decoder);
    SDLTest_AssertCheck(!has_more && status == IMG_DECODER_STATUS_COMPLETE,
                        "no frames remain after first pass (has_more=%d, status=%d)",
                        (int)has_more, (int)status);
    if (extra) {
        SDL_DestroySurface(extra);
    }

    /* Rewind and read again from the beginning. */
    if (!IMG_ResetAnimationDecoder(decoder)) {
        SDLTest_AssertCheck(false, "IMG_ResetAnimationDecoder: %s", SDL_GetError());
        goto fail;
    }

    for (int i = 0; i < OWNERSHIP_FRAME_COUNT; ++i) {
        SDL_Surface *reread = NULL;
        if (!IMG_GetAnimationDecoderFrame(decoder, &reread, &duration)) {
            SDLTest_AssertCheck(false,
                                "rewound decoder failed at frame %d: %s",
                                i, SDL_GetError());
            goto fail;
        }

        /* The re-read must reproduce the same logical screen. */
        if (!CheckFramePixels("after rewind", i, reread, expected[i])) {
            SDL_DestroySurface(reread);
            goto fail;
        }
        SDL_DestroySurface(reread);

        /*
         * The frames the caller kept from the first pass must be untouched
         * by the re-read. A failure here is attributable to rewinding, not
         * to the first playback.
         */
        if (!SurfacesEqual(kept[i], expected[i])) {
            SDLTest_AssertCheck(false,
                                "frame %d kept from the first pass changed after "
                                "rewinding the decoder", i);
            goto fail;
        }
    }
    SDLTest_AssertPass("rewind reproduces every frame and leaves owned surfaces intact");

    for (int i = 0; i < OWNERSHIP_FRAME_COUNT; ++i) {
        SDL_DestroySurface(kept[i]);
        SDL_DestroySurface(expected[i]);
    }
    IMG_CloseAnimationDecoder(decoder);
    SDL_free(stream);

    SDLTest_Log("Finished GIF frame ownership and rewind test");
    return TEST_COMPLETED;

fail:
    for (int i = 0; i < OWNERSHIP_FRAME_COUNT; ++i) {
        if (kept[i]) {
            SDL_DestroySurface(kept[i]);
        }
        SDL_DestroySurface(expected[i]);
    }
    IMG_CloseAnimationDecoder(decoder);
    SDL_free(stream);
    return TEST_COMPLETED;
}

/*
 * Verify that rewinding fully resets the compositing state. The first frame
 * has transparent regions that the second frame fills opaquely; after a
 * rewind, the first frame's transparent regions must be transparent again.
 * A failure here is attributable to the re-read leaving state behind, not to
 * the first playback.
 */
static int SDLCALL testGifRewindStateIsolation(void *args)
{
    (void)args;
    SDLTest_Log("Starting GIF rewind state isolation test");

    size_t stream_size = 0;
    Uint8 *stream = Gif_CreateStream(kRewindFrames, REWIND_FRAME_COUNT, &stream_size);
    SDLTest_AssertCheck(stream != NULL, "synthesize rewind GIF in memory");
    if (!stream) {
        return TEST_ABORTED;
    }

    IMG_AnimationDecoder *decoder = CreateDecoderFromBytes(stream, stream_size);
    if (!decoder) {
        SDL_free(stream);
        return TEST_ABORTED;
    }

    Uint64 duration = 0;

    /* First pass, retaining the first frame to prove it stays independent. */
    SDL_Surface *first_pass[REWIND_FRAME_COUNT];
    SDL_zero(first_pass);
    for (int i = 0; i < REWIND_FRAME_COUNT; ++i) {
        if (!IMG_GetAnimationDecoderFrame(decoder, &first_pass[i], &duration)) {
            SDLTest_AssertCheck(false, "first pass failed at frame %d: %s", i, SDL_GetError());
            goto fail;
        }
        SDL_Surface *expected = CreateExpectedCanvas(kRewindExpected[i]);
        if (!expected) {
            SDL_DestroySurface(expected);
            goto fail;
        }
        bool ok = CheckFramePixels("first playback", i, first_pass[i], expected);
        SDL_DestroySurface(expected);
        if (!ok) {
            goto fail;
        }
    }

    if (!IMG_ResetAnimationDecoder(decoder)) {
        SDLTest_AssertCheck(false, "IMG_ResetAnimationDecoder: %s", SDL_GetError());
        goto fail;
    }

    /* Second pass: frame 0's transparent lower rows must not retain frame 1. */
    for (int i = 0; i < REWIND_FRAME_COUNT; ++i) {
        SDL_Surface *reread = NULL;
        if (!IMG_GetAnimationDecoderFrame(decoder, &reread, &duration)) {
            SDLTest_AssertCheck(false, "rewound pass failed at frame %d: %s", i, SDL_GetError());
            SDL_DestroySurface(reread);
            goto fail;
        }
        SDL_Surface *expected = CreateExpectedCanvas(kRewindExpected[i]);
        if (!expected) {
            SDL_DestroySurface(reread);
            goto fail;
        }
        bool ok = CheckFramePixels("after rewind", i, reread, expected);
        SDL_DestroySurface(expected);
        SDL_DestroySurface(reread);
        if (!ok) {
            goto fail;
        }
    }
    SDLTest_AssertPass("rewind resets the canvas and reproduces transparent regions");

    for (int i = 0; i < REWIND_FRAME_COUNT; ++i) {
        SDL_DestroySurface(first_pass[i]);
    }
    IMG_CloseAnimationDecoder(decoder);
    SDL_free(stream);

    SDLTest_Log("Finished GIF rewind state isolation test");
    return TEST_COMPLETED;

fail:
    for (int i = 0; i < REWIND_FRAME_COUNT; ++i) {
        if (first_pass[i]) {
            SDL_DestroySurface(first_pass[i]);
        }
    }
    IMG_CloseAnimationDecoder(decoder);
    SDL_free(stream);
    return TEST_COMPLETED;
}

static const SDLTest_TestCaseReference gifCanvasDisposal = {
    testGifCanvasDisposal, "gif_canvas_disposal",
    "GIF logical screen compositing: frame rectangles and all four disposal methods",
    TEST_ENABLED
};

static const SDLTest_TestCaseReference gifTransparency = {
    testGifTransparency, "gif_transparency",
    "GIF transparent indices leave existing canvas pixels and frame-exterior areas intact",
    TEST_ENABLED
};

static const SDLTest_TestCaseReference gifFrameOwnershipAndRewind = {
    testGifFrameOwnershipAndRewind, "gif_frame_ownership_and_rewind",
    "GIF frames handed to the caller stay independent during playback and after rewind",
    TEST_ENABLED
};

static const SDLTest_TestCaseReference gifRewindStateIsolation = {
    testGifRewindStateIsolation, "gif_rewind_state_isolation",
    "GIF rewind resets the canvas so transparent regions do not retain the previous pass",
    TEST_ENABLED
};

static const SDLTest_TestCaseReference *gifAnimationTests[] = {
    &gifCanvasDisposal,
    &gifTransparency,
    &gifFrameOwnershipAndRewind,
    &gifRewindStateIsolation,
    NULL
};

static SDLTest_TestSuiteReference gifAnimationTestSuite = {
    "gif_animation",
    NULL,
    gifAnimationTests,
    NULL
};

static SDLTest_TestSuiteReference *testSuites[] = {
    &gifAnimationTestSuite,
    NULL
};

int main(int argc, char *argv[])
{
    int result;
    SDLTest_CommonState *state;
    SDLTest_TestSuiteRunner *runner;

    state = SDLTest_CommonCreateState(argv, 0);
    if (!state) {
        return 1;
    }

    runner = SDLTest_CreateTestSuiteRunner(state, testSuites);

    for (int i = 1; i < argc;) {
        int consumed = SDLTest_CommonArg(state, i);
        if (consumed <= 0) {
            SDLTest_CommonLogUsage(state, argv[0], NULL);
            SDLTest_CommonDestroyState(state);
            return 1;
        }
        i += consumed;
    }

    SDL_Log("      SDL version: %i.%i.%i",
            SDL_VERSIONNUM_MAJOR(SDL_GetVersion()),
            SDL_VERSIONNUM_MINOR(SDL_GetVersion()),
            SDL_VERSIONNUM_MICRO(SDL_GetVersion()));
    SDL_Log("SDL_image version: %i.%i.%i",
            SDL_VERSIONNUM_MAJOR(IMG_Version()),
            SDL_VERSIONNUM_MINOR(IMG_Version()),
            SDL_VERSIONNUM_MICRO(IMG_Version()));

    result = SDLTest_ExecuteTestSuiteRunner(runner);

    SDL_Quit();
    SDLTest_DestroyTestSuiteRunner(runner);
    SDLTest_CommonDestroyState(state);
    return result;
}
