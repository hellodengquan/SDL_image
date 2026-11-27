/*
  Copyright 1997-2026 Sam Lantinga
  Copyright 2022 Collabora Ltd.

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/

#include <SDL3_image/SDL_image.h>

#include <SDL3/SDL.h>
#include <SDL3/SDL_test.h>

#if defined(SDL_PLATFORM_OS2) || defined(SDL_PLATFORM_WIN32)
static const char pathsep[] = "\\";
#elif defined(SDL_PLATFORM_RISCOS)
static const char pathsep[] = ".";
#else
static const char pathsep[] = "/";
#endif

#if defined(__APPLE__) && !defined(SDL_IMAGE_USE_COMMON_BACKEND)
# define USING_IMAGEIO 1
#else
# define USING_IMAGEIO 0
#endif

typedef enum
{
    TEST_FILE_DIST,
    TEST_FILE_BUILT
} TestFileType;

static bool
GetStringBoolean(const char *value, bool default_value)
{
    if (!value || !*value) {
        return default_value;
    }
    if (*value == '0' || SDL_strcasecmp(value, "false") == 0) {
        return false;
    }
    return true;
}

/*
 * Return the absolute path to a resource file, similar to GLib's
 * g_test_build_filename().
 *
 * If type is TEST_FILE_DIST, look for it in $SDL_TEST_SRCDIR or next
 * to the executable.
 *
 * If type is TEST_FILE_BUILT, look for it in $SDL_TEST_BUILDDIR or next
 * to the executable.
 *
 * Fails and returns NULL if out of memory.
 */
static char *
GetTestFilename(TestFileType type, const char *file)
{
    const char *base;
    char *path = NULL;
    bool needPathSep = true;

    if (type == TEST_FILE_DIST) {
        base = SDL_getenv("SDL_TEST_SRCDIR");
    } else {
        base = SDL_getenv("SDL_TEST_BUILDDIR");
    }

    if (base == NULL) {
        base = SDL_GetBasePath();
        /* SDL_GetBasePath() guarantees a trailing path separator */
        needPathSep = false;
    }

    if (base != NULL) {
        size_t len = SDL_strlen(base) + SDL_strlen(pathsep) + SDL_strlen(file) + 1;

        path = SDL_malloc(len);
        if (path == NULL) {
            return NULL;
        }

        if (needPathSep) {
            SDL_snprintf(path, len, "%s%s%s", base, pathsep, file);
        } else {
            SDL_snprintf(path, len, "%s%s", base, file);
        }
    } else {
        path = SDL_strdup(file);
        if (path == NULL) {
            return NULL;
        }
    }

    return path;
}

static SDLTest_CommonState *state;

typedef struct
{
    const char *name;
    const char *sample;
    const char *reference;
    int w;
    int h;
    int tolerance;
    bool canLoad;
    bool canSave;
    bool (SDLCALL * checkFunction)(SDL_IOStream *src);
    SDL_Surface *(SDLCALL * loadFunction)(SDL_IOStream *src);
} Format;

static const Format formats[] =
{
    {
        "AVIF",
        "sample.avif",
        "sample.bmp",
        23,
        42,
        300,
#ifdef LOAD_AVIF
        true,
#else
        false,
#endif
#if defined(SAVE_AVIF) && SAVE_AVIF
        true,
#else
        false,
#endif
        IMG_isAVIF,
        IMG_LoadAVIF_IO,
    },
    {
        "BMP",
        "sample.bmp",
        "sample.png",
        23,
        42,
        0,              /* lossless */
#ifdef LOAD_BMP
        true,
#else
        false,
#endif
#if defined(SAVE_BMP) && SAVE_BMP
        true,
#else
        false,
#endif
        IMG_isBMP,
        IMG_LoadBMP_IO,
    },
    {
        "CUR",
        "sample.cur",
        "sample.bmp",
        23,
        42,
        0,              /* lossless */
#ifdef LOAD_BMP
        true,
#else
        false,
#endif
        true,      /* can save */
        IMG_isCUR,
        IMG_LoadCUR_IO,
    },
    {
        "GIF",
        "palette.gif",
        "palette.bmp",
        23,
        42,
        10,             /* lossless indexed, dithered rgba */
#if USING_IMAGEIO || defined(LOAD_GIF)
        true,
#else
        false,
#endif
#if defined(SAVE_GIF) && SAVE_GIF
        true,
#else
        false,
#endif
        IMG_isGIF,
        IMG_LoadGIF_IO,
    },
    {
        "ICO",
        "sample.ico",
        "sample.bmp",
        23,
        42,
        0,              /* lossless */
#ifdef LOAD_BMP
        true,
#else
        false,
#endif
        true,      /* can save */
        IMG_isICO,
        IMG_LoadICO_IO,
    },
    {
        "JPG",
        "sample.jpg",
        "sample.bmp",
        23,
        42,
        100,
#if (USING_IMAGEIO && defined(JPG_USES_IMAGEIO)) || defined(SDL_IMAGE_USE_WIC_BACKEND) || defined(LOAD_JPG)
        true,
#else
        false,
#endif
#if defined(SAVE_JPG) && SAVE_JPG
        true,
#else
        false,
#endif
        IMG_isJPG,
        IMG_LoadJPG_IO,
    },
#if 0 /* Different versions of JXL yield different output images */
    {
        "JXL",
        "sample.jxl",
        "sample.bmp",
        23,
        42,
        300,
#ifdef LOAD_JXL
        true,
#else
        false,
#endif
        false,      /* can save */
        IMG_isJXL,
        IMG_LoadJXL_IO,
    },
#endif
#if 0
    {
        "LBM",
        "sample.lbm",
        "sample.bmp",
        23,
        42,
        0,              /* lossless? */
#ifdef LOAD_LBM
        true,
#else
        false,
#endif
        false,      /* can save */
        IMG_isLBM,
        IMG_LoadLBM_IO,
    },
#endif
    {
        "PCX",
        "sample.pcx",
        "sample.bmp",
        23,
        42,
        0,              /* lossless? */
#ifdef LOAD_PCX
        true,
#else
        false,
#endif
        false,      /* can save */
        IMG_isPCX,
        IMG_LoadPCX_IO,
    },
    {
        "PNG",
        "sample.png",
        "sample.bmp",
        23,
        42,
        0,              /* lossless */
#if (USING_IMAGEIO && defined(PNG_USES_IMAGEIO)) || defined(SDL_IMAGE_USE_WIC_BACKEND) || defined(LOAD_PNG)
        true,
#else
        false,
#endif
#if defined(SAVE_PNG) && SAVE_PNG
        true,
#else
        false,
#endif
        IMG_isPNG,
        IMG_LoadPNG_IO,
    },
    {
        "PNG-grey1",
        "grey1.png",
        "grey1.bmp",
        2,
        1,
        0, /* lossless */
#if (USING_IMAGEIO && defined(PNG_USES_IMAGEIO)) || defined(SDL_IMAGE_USE_WIC_BACKEND) || defined(LOAD_PNG)
        true,
#else
        false,
#endif
        false,
        IMG_isPNG,
        IMG_LoadPNG_IO,
    },
    {
        "PNG-grey2",
        "grey2.png",
        "grey2.bmp",
        4,
        1,
        0, /* lossless */
#if (USING_IMAGEIO && defined(PNG_USES_IMAGEIO)) || defined(SDL_IMAGE_USE_WIC_BACKEND) || defined(LOAD_PNG)
        true,
#else
        false,
#endif
        false,
        IMG_isPNG,
        IMG_LoadPNG_IO,
    },
    {
        "PNG-grey4",
        "grey4.png",
        "grey4.bmp",
        16,
        1,
        0, /* lossless */
#if (USING_IMAGEIO && defined(PNG_USES_IMAGEIO)) || defined(SDL_IMAGE_USE_WIC_BACKEND) || defined(LOAD_PNG)
        true,
#else
        false,
#endif
        false,
        IMG_isPNG,
        IMG_LoadPNG_IO,
    },
    {
        "PNG-grey8",
        "grey8.png",
        "grey8.bmp",
        256,
        1,
        0, /* lossless */
#if (USING_IMAGEIO && defined(PNG_USES_IMAGEIO)) || defined(SDL_IMAGE_USE_WIC_BACKEND) || defined(LOAD_PNG)
        true,
#else
        false,
#endif
        false,
        IMG_isPNG,
        IMG_LoadPNG_IO,
    },
    {
        "PNM",
        "sample.pnm",
        "sample.bmp",
        23,
        42,
        0,              /* lossless */
#ifdef LOAD_PNM
        true,
#else
        false,
#endif
        false,      /* can save */
        IMG_isPNM,
        IMG_LoadPNM_IO,
    },
    {
        "QOI",
        "sample.qoi",
        "sample.bmp",
        23,
        42,
        0,              /* lossless */
#ifdef LOAD_QOI
        true,
#else
        false,
#endif
        false,      /* can save */
        IMG_isQOI,
        IMG_LoadQOI_IO,
    },
    {
        "SVG",
        "svg.svg",
        "svg.bmp",
        32,
        32,
        100,
#ifdef LOAD_SVG
        true,
#else
        false,
#endif
        false,      /* can save */
        IMG_isSVG,
        IMG_LoadSVG_IO,
    },
    {
        "SVG-sized",
        "svg.svg",
        "svg64.bmp",
        64,
        64,
        100,
#ifdef LOAD_SVG
        true,
#else
        false,
#endif
        false,      /* can save */
        IMG_isSVG,
        IMG_LoadSVG_IO,
    },
    {
        "SVG-class",
        "svg-class.svg",
        "svg-class.bmp",
        82,
        82,
        0,              /* lossless? */
#ifdef LOAD_SVG
        true,
#else
        false,
#endif
        false,      /* can save */
        IMG_isSVG,
        IMG_LoadSVG_IO,
    },
    {
        "TGA",
        "sample.tga",
        "sample.bmp",
        23,
        42,
        0,              /* lossless? */
#if USING_IMAGEIO || defined(LOAD_TGA)
        true,
#else
        false,
#endif
#if defined(SAVE_TGA) && SAVE_TGA
        true,
#else
        false,
#endif
        NULL,
        IMG_LoadTGA_IO,
    },
    {
        "TIF",
        "sample.tif",
        "sample.bmp",
        23,
        42,
        0,              /* lossless */
#if USING_IMAGEIO || defined(SDL_IMAGE_USE_WIC_BACKEND) || defined(LOAD_TIF)
        true,
#else
        false,
#endif
        false,      /* can save */
        IMG_isTIF,
        IMG_LoadTIF_IO,
    },
    {
        "WEBP",
        "sample.webp",
        "sample.bmp",
        23,
        42,
        300,
#ifdef LOAD_WEBP
        true,
#else
        false,
#endif
#if defined(SAVE_WEBP) && SAVE_WEBP
        true,
#else
        false,
#endif
        IMG_isWEBP,
        IMG_LoadWEBP_IO,
    },
    {
        "XCF",
        "sample.xcf",
        "sample.bmp",
        23,
        42,
        0,              /* lossless */
#ifdef LOAD_XCF
        true,
#else
        false,
#endif
        false,      /* can save */
        IMG_isXCF,
        IMG_LoadXCF_IO,
    },
    {
        "XPM",
        "sample.xpm",
        "sample.bmp",
        23,
        42,
        0,              /* lossless */
#ifdef LOAD_XPM
        true,
#else
        false,
#endif
        false,      /* can save */
        IMG_isXPM,
        IMG_LoadXPM_IO,
    },
#if 0
    {
        "XV",
        "sample.xv",
        "sample.bmp",
        23,
        42,
        0,              /* lossless? */
#ifdef LOAD_XV
        true,
#else
        false,
#endif
        false,      /* can save */
        IMG_isXV,
        IMG_LoadXV_IO,
    },
#endif
};

static bool
StrHasSuffix(const char *str, const char *suffix)
{
    size_t str_len = SDL_strlen(str);
    size_t suffix_len = SDL_strlen(suffix);

    return (str_len >= suffix_len
            && SDL_strcmp(str + (str_len - suffix_len), suffix) == 0);
}

typedef enum
{
    LOAD_CONVENIENCE = 0,
    LOAD_IO,
    LOAD_TYPED_IO,
    LOAD_FORMAT_SPECIFIC,
    LOAD_SIZED
} LoadMode;

/* Convert to RGBA for comparison, if necessary */
static bool
ConvertToRgba32(SDL_Surface **surface_p)
{
    if ((*surface_p)->format != SDL_PIXELFORMAT_RGBA32) {
        SDL_Surface *temp;

        SDL_ClearError();
        temp = SDL_ConvertSurface(*surface_p, SDL_PIXELFORMAT_RGBA32);
        SDLTest_AssertCheck(temp != NULL,
                            "Converting to RGBA should succeed (%s)",
                            SDL_GetError());
        if (temp == NULL) {
            return false;
        }
        SDL_DestroySurface(*surface_p);
        *surface_p = temp;
    }
    return true;
}

static void
DumpPixels(const char *filename, SDL_Surface *surface)
{
    const SDL_Palette *palette = SDL_GetSurfacePalette(surface);
    const unsigned char *pixels = surface->pixels;
    const unsigned char *p;
    size_t w, h, pitch;
    size_t i, j;

    SDL_Log("%s:\n", filename);

    if (palette) {
        size_t n = 0;

        if (palette->ncolors >= 0) {
            n = (size_t) palette->ncolors;
        }

        SDL_Log("  Palette:\n");
        for (i = 0; i < n; i++) {
            SDL_Log("    RGBA[0x%02x] = %02x%02x%02x%02x\n",
                    (unsigned) i,
                    palette->colors[i].r,
                    palette->colors[i].g,
                    palette->colors[i].b,
                    palette->colors[i].a);
        }
    }

    if (surface->w < 0) {
        SDL_Log("    Invalid width %d\n", surface->w);
        return;
    }

    if (surface->h < 0) {
        SDL_Log("    Invalid height %d\n", surface->h);
        return;
    }

    if (surface->pitch < 0) {
        SDL_Log("    Invalid pitch %d\n", surface->pitch);
        return;
    }

    w = (size_t) surface->w;
    h = (size_t) surface->h;
    pitch = (size_t) surface->pitch;

    SDL_Log("  Pixels:\n");

    for (j = 0; j < h; j++) {
        SDL_Log("    ");

        for (i = 0; i < w; i++) {
            p = pixels + (j * pitch) + (i * SDL_BYTESPERPIXEL(surface->format));

            switch (SDL_BITSPERPIXEL(surface->format)) {
                case 1:
                case 4:
                case 8:
                    SDL_Log("%02x ", *p);
                    break;

                case 12:
                case 15:
                case 16:
                    SDL_Log("%02x", *p++);
                    SDL_Log("%02x ", *p);
                    break;

                case 24:
                    SDL_Log("%02x", *p++);
                    SDL_Log("%02x", *p++);
                    SDL_Log("%02x ", *p);
                    break;

                case 32:
                    SDL_Log("%02x", *p++);
                    SDL_Log("%02x", *p++);
                    SDL_Log("%02x", *p++);
                    SDL_Log("%02x ", *p);
                    break;
            }
        }

        SDL_Log("\n");
    }
}

#if defined(LOAD_BMP)

typedef struct
{
    int w;
    int h;
} IconSize;

/* Return the image with the given dimensions from an icon's size list, or
 * NULL if it isn't there. The surfaces stay owned by the icon.
 */
static SDL_Surface *
GetIconImage(SDL_Surface *icon, int w, int h)
{
    SDL_Surface **images;
    SDL_Surface *image = NULL;
    int count = 0;
    int i;

    images = SDL_GetSurfaceImages(icon, &count);
    if (images == NULL) {
        return NULL;
    }
    for (i = 0; i < count; ++i) {
        if (images[i]->w == w && images[i]->h == h) {
            image = images[i];
            break;
        }
    }
    SDL_free(images);
    return image;
}

/* Check that an icon exposes every expected size exactly once, and nothing else. */
static void
CheckIconSizeList(SDL_Surface *icon, const IconSize *sizes, int num_sizes, const char *name)
{
    SDL_Surface **images;
    int num_images = 0;
    int i, j;

    images = SDL_GetSurfaceImages(icon, &num_images);
    if (!SDLTest_AssertCheck(images != NULL,
                             "%s: getting the image list should succeed (%s)",
                             name, SDL_GetError())) {
        return;
    }

    SDLTest_AssertCheck(images[0] == icon,
                        "%s: the loaded surface should be the first image",
                        name);
    SDLTest_AssertCheck(num_images == num_sizes,
                        "%s: expected %d image(s), got %d",
                        name, num_sizes, num_images);
    SDLTest_AssertCheck(SDL_SurfaceHasAlternateImages(icon) == (num_sizes > 1),
                        "%s: alternate images should be present exactly when there is more than one image",
                        name);

    for (i = 0; i < num_sizes; ++i) {
        int found = 0;

        for (j = 0; j < num_images; ++j) {
            if (images[j]->w == sizes[i].w && images[j]->h == sizes[i].h) {
                ++found;
            }
        }
        SDLTest_AssertCheck(found == 1,
                            "%s: expected exactly one %dx%d image, found %d",
                            name, sizes[i].w, sizes[i].h, found);
    }

    for (j = 0; j < num_images; ++j) {
        bool expected = false;

        for (i = 0; i < num_sizes; ++i) {
            if (images[j]->w == sizes[i].w && images[j]->h == sizes[i].h) {
                expected = true;
            }
        }
        SDLTest_AssertCheck(expected,
                            "%s: unexpected %dx%d image",
                            name, images[j]->w, images[j]->h);
    }

    SDL_free(images);
}

static void
CheckIconPixel(SDL_Surface *image, int x, int y,
               Uint8 r, Uint8 g, Uint8 b, Uint8 a,
               const char *name)
{
    Uint8 actual_r = 0, actual_g = 0, actual_b = 0, actual_a = 0;

    if (!SDLTest_AssertCheck(image != NULL,
                             "%s: an image is available to read pixel %d,%d",
                             name, x, y)) {
        return;
    }
    if (!SDLTest_AssertCheck(SDL_ReadSurfacePixel(image, x, y, &actual_r, &actual_g, &actual_b, &actual_a),
                             "%s: reading pixel %d,%d of the %dx%d image should succeed (%s)",
                             name, x, y, image->w, image->h, SDL_GetError())) {
        return;
    }
    SDLTest_AssertCheck(actual_r == r && actual_g == g && actual_b == b && actual_a == a,
                        "%s: pixel %d,%d of the %dx%d image should be rgba(%u,%u,%u,%u), got rgba(%u,%u,%u,%u)",
                        name, x, y, image->w, image->h,
                        r, g, b, a, actual_r, actual_g, actual_b, actual_a);
}

/* Compare two same-size images, alpha included, so that the transparency of
 * the edges is part of the comparison.
 */
static void
CompareIconImages(SDL_Surface *image, SDL_Surface *reference, const char *description)
{
    int differences = 0;
    int first_x = 0, first_y = 0;
    int x, y;

    if (!SDLTest_AssertCheck(image != NULL && reference != NULL,
                             "%s: both images should exist",
                             description)) {
        return;
    }
    if (!SDLTest_AssertCheck(image->w == reference->w && image->h == reference->h,
                             "%s: expected a %dx%d image, got %dx%d",
                             description, reference->w, reference->h, image->w, image->h)) {
        return;
    }

    for (y = 0; y < image->h; ++y) {
        for (x = 0; x < image->w; ++x) {
            Uint8 r = 0, g = 0, b = 0, a = 0;
            Uint8 expected_r = 0, expected_g = 0, expected_b = 0, expected_a = 0;

            if (!SDL_ReadSurfacePixel(image, x, y, &r, &g, &b, &a) ||
                !SDL_ReadSurfacePixel(reference, x, y, &expected_r, &expected_g, &expected_b, &expected_a)) {
                SDLTest_LogError("%s: reading pixel %d,%d failed (%s)", description, x, y, SDL_GetError());
                ++differences;
                continue;
            }
            if (r != expected_r || g != expected_g || b != expected_b || a != expected_a) {
                if (differences == 0) {
                    first_x = x;
                    first_y = y;
                }
                ++differences;
            }
        }
    }

    SDLTest_AssertCheck(differences == 0,
                        "%s: the %dx%d images should match, %d pixel(s) differ, first at %d,%d",
                        description, image->w, image->h, differences, first_x, first_y);
}

/* The artwork each embedded image carries. Only the image actually decodable
 * at each size can match this.
 */
static void
CheckIconArtwork(SDL_Surface *icon, const char *name)
{
    SDL_Surface *image;

    image = GetIconImage(icon, 16, 16);
    if (SDLTest_AssertCheck(image != NULL, "%s: the 16x16 image should be present", name)) {
        CheckIconPixel(image, 0, 0, 0, 0, 0, 0, name);
        CheckIconPixel(image, 15, 15, 0, 0, 0, 0, name);
        CheckIconPixel(image, 8, 8, 255, 0, 0, 255, name);
    }

    image = GetIconImage(icon, 32, 32);
    if (SDLTest_AssertCheck(image != NULL, "%s: the 32x32 image should be present", name)) {
        /* The border is transparent through the AND mask even though the
         * bitmap itself is opaque. */
        CheckIconPixel(image, 0, 0, 0, 0, 0, 0, name);
        /* The alpha channel of the bitmap is honoured where the mask is clear. */
        CheckIconPixel(image, 3, 3, 0, 255, 0, 0, name);
        CheckIconPixel(image, 4, 4, 0, 255, 0, 128, name);
        CheckIconPixel(image, 16, 16, 0, 255, 0, 255, name);
    }

    image = GetIconImage(icon, 48, 48);
    if (SDLTest_AssertCheck(image != NULL, "%s: the 48x48 image should be present", name)) {
        CheckIconPixel(image, 0, 0, 0, 0, 0, 0, name);
        CheckIconPixel(image, 47, 0, 0, 0, 0, 0, name);
        CheckIconPixel(image, 24, 24, 0, 0, 255, 255, name);
    }
}

static SDL_Surface *
LoadIconTestFile(const char *file)
{
    char *filename;
    SDL_IOStream *src;
    SDL_Surface *surface;

    filename = GetTestFilename(TEST_FILE_DIST, file);
    if (!SDLTest_AssertCheck(filename != NULL,
                             "Building filename for %s should succeed (%s)",
                             file, SDL_GetError())) {
        return NULL;
    }

    src = SDL_IOFromFile(filename, "rb");
    if (!SDLTest_AssertCheck(src != NULL,
                             "Opening %s should succeed (%s)",
                             filename, SDL_GetError())) {
        SDL_free(filename);
        return NULL;
    }

    SDL_ClearError();
    SDLTest_AssertPass("About to call IMG_LoadICO_IO(\"%s\")", filename);
    surface = IMG_LoadICO_IO(src);
    SDLTest_AssertCheck(surface != NULL,
                        "Loading %s should succeed (%s)",
                        filename, SDL_GetError());

    SDL_CloseIO(src);
    SDL_free(filename);
    return surface;
}

#endif /* LOAD_BMP */

static void
FormatLoadTest(const Format *format,
               LoadMode mode)
{
    SDL_Surface *reference = NULL;
    SDL_Surface *surface = NULL;
    SDL_IOStream *src = NULL;
    char *filename = NULL;
    char *refFilename = NULL;
    int diff;

    SDL_ClearError();
    filename = GetTestFilename(TEST_FILE_DIST, format->sample);
    if (!SDLTest_AssertCheck(filename != NULL,
                             "Building filename should succeed (%s)",
                             SDL_GetError())) {
        goto out;
    }

    SDL_ClearError();
    refFilename = GetTestFilename(TEST_FILE_DIST, format->reference);
    if (!SDLTest_AssertCheck(refFilename != NULL,
                             "Building ref filename should succeed (%s)",
                             SDL_GetError())) {
        goto out;
    }

    if (StrHasSuffix(format->reference, ".bmp")) {
        SDL_ClearError();
        SDLTest_AssertPass("About to call SDL_LoadBMP(\"%s\")", refFilename);
        reference = SDL_LoadBMP(refFilename);
        if (!SDLTest_AssertCheck(reference != NULL,
                                 "Loading reference should succeed (%s)",
                                 SDL_GetError())) {
            goto out;
        }
    }
    else if (StrHasSuffix (format->reference, ".png")) {
#ifdef LOAD_PNG
        SDL_ClearError();
        SDLTest_AssertPass("About to call IMG_Load(\"%s\")", refFilename);
        reference = IMG_Load(refFilename);
        if (!SDLTest_AssertCheck(reference != NULL,
                                 "Loading reference should succeed (%s)",
                                 SDL_GetError())) {
            goto out;
        }
#endif
    }

    if (mode != LOAD_CONVENIENCE) {
        SDL_ClearError();
        SDLTest_AssertPass("About to call SDL_IOFromFile(\"%s\", \"rb\")", refFilename);
        src = SDL_IOFromFile(filename, "rb");
        SDLTest_AssertCheck(src != NULL,
                            "Opening %s should succeed (%s)",
                            filename, SDL_GetError());
        if (src == NULL)
            goto out;
    }

    SDL_ClearError();
    switch (mode) {
        case LOAD_CONVENIENCE:
            SDLTest_AssertPass("About to call IMG_Load(\"%s\")", filename);
            surface = IMG_Load(filename);
            break;

        case LOAD_IO:
            if (format->checkFunction != NULL) {
                SDL_IOStream *ref_src;
                int check;

                SDLTest_AssertPass("About to call SDL_IOFromFile(\"%s\", \"rb\")", refFilename);
                ref_src = SDL_IOFromFile(refFilename, "rb");
                SDLTest_AssertCheck(ref_src != NULL,
                                    "Opening %s should succeed (%s)",
                                    refFilename, SDL_GetError());
                if (ref_src != NULL) {
                    SDLTest_AssertPass("About to call IMG_Is%s(<reference>)", format->name);
                    check = format->checkFunction(ref_src);
                    SDLTest_AssertCheck(!check,
                                        "Should not detect %s as %s -> %d",
                                        refFilename, format->name, check);
                    SDL_CloseIO(ref_src);
                }
            }

            if (format->checkFunction != NULL) {
                SDLTest_AssertPass("About to call IMG_Is%s(<src>)", format->name);
                int check = format->checkFunction(src);

                SDLTest_AssertCheck(check,
                                    "Should detect %s as %s -> %d",
                                    filename, format->name, check);
            }

            SDL_ClearError();
            SDLTest_AssertPass("About to call IMG_Load_IO(<src>, true)");
            surface = IMG_Load_IO(src, true);
            src = NULL;      /* ownership taken */
            break;

        case LOAD_TYPED_IO:
            SDLTest_AssertPass("About to call IMG_LoadTyped_IO(<src>, true, \"%s\")", format->name);
            surface = IMG_LoadTyped_IO(src, true, format->name);
            src = NULL;      /* ownership taken */
            break;

        case LOAD_FORMAT_SPECIFIC:
            SDLTest_AssertPass("About to call IMG_Load%s_IO(<src>)", format->name);
            surface = format->loadFunction(src);
            break;

        case LOAD_SIZED:
            if (SDL_strcmp(format->name, "SVG-sized") == 0) {
                surface = IMG_LoadSizedSVG_IO(src, 64, 64);
            }
            break;
    }

    if (!SDLTest_AssertCheck(surface != NULL,
                             "Load %s (%s)", filename, SDL_GetError())) {
        goto out;
    }

    SDLTest_AssertCheck(surface->w == format->w,
                        "Expected width %d px, got %d",
                        format->w, surface->w);
    SDLTest_AssertCheck(surface->h == format->h,
                        "Expected height %d px, got %d",
                        format->h, surface->h);

    if (GetStringBoolean(SDL_getenv("SDL_IMAGE_TEST_DEBUG"), false)) {
        DumpPixels(filename, surface);
    }

    if (reference != NULL) {
        ConvertToRgba32(&reference);
        ConvertToRgba32(&surface);
        diff = SDLTest_CompareSurfaces(surface, reference, format->tolerance);
        SDLTest_AssertCheck(diff == 0,
                            "Surface differed from reference by at most %d in %d pixels",
                            format->tolerance, diff);
        if (diff != 0 || GetStringBoolean(SDL_getenv("SDL_IMAGE_TEST_DEBUG"), false)) {
            DumpPixels(filename, surface);
            DumpPixels(refFilename, reference);
        }
    }

out:
    if (surface != NULL) {
        SDL_DestroySurface(surface);
    }
    if (reference != NULL) {
        SDL_DestroySurface(reference);
    }
    if (src != NULL) {
        SDL_CloseIO(src);
    }
    if (refFilename != NULL) {
        SDL_free(refFilename);
    }
    if (filename != NULL) {
        SDL_free(filename);
    }
}

static void
FormatSaveTest(const Format *format,
               bool rw)
{
    char *refFilename = NULL;
    char filename[64] = { 0 };
    SDL_Surface *reference = NULL;
    SDL_Surface *surface = NULL;
    SDL_Surface *indexed_surface = NULL;
    SDL_IOStream *dest = NULL;
    int diff;
    bool result;

    SDL_snprintf(filename, sizeof(filename),
                 "save%s.%s",
                 rw ? "Rwops" : "",
                 format->name);

    SDL_ClearError();
    refFilename = GetTestFilename(TEST_FILE_DIST, "sample.bmp");
    if (!SDLTest_AssertCheck(refFilename != NULL,
                             "Building ref filename should succeed (%s)",
                             SDL_GetError())) {
        goto out;
    }

    SDL_ClearError();
    reference = SDL_LoadBMP(refFilename);
    if (!SDLTest_AssertCheck(reference != NULL,
                             "Loading reference should succeed (%s)",
                             SDL_GetError())) {
        goto out;
    }

    SDL_ClearError();
    if (rw) {
        dest = SDL_IOFromFile(filename, "wb");
        result = IMG_SaveTyped_IO(reference, dest, false, format->name);
        SDL_CloseIO(dest);
    } else {
        result = IMG_Save(reference, filename);
    }

    SDLTest_AssertCheck(result, "Save %s (%s)", filename, SDL_GetError());

    if (format->canLoad) {
        SDL_ClearError();
        SDLTest_AssertPass("About to call IMG_Load(\"%s\")", filename);
        surface = IMG_Load(filename);

        if (!SDLTest_AssertCheck(surface != NULL,
                                 "Load %s (%s)", "saved file", SDL_GetError())) {
            goto out;
        }

        ConvertToRgba32(&reference);
        ConvertToRgba32(&surface);

        SDLTest_AssertCheck(surface->w == format->w,
                            "Expected width %d px, got %d",
                            format->w, surface->w);
        SDLTest_AssertCheck(surface->h == format->h,
                            "Expected height %d px, got %d",
                            format->h, surface->h);

        diff = SDLTest_CompareSurfaces(surface, reference, format->tolerance);
        SDLTest_AssertCheck(diff == 0,
                            "Surface differed from reference by at most %d in %d pixels",
                            format->tolerance, diff);
        if (diff != 0 || GetStringBoolean(SDL_getenv("SDL_IMAGE_TEST_DEBUG"), false)) {
            DumpPixels(filename, surface);
            DumpPixels(refFilename, reference);
        }
    }

    SDLTest_Log("Saving an indexed surface without palette MUST fail");
    indexed_surface = SDL_CreateSurface(32, 32, SDL_PIXELFORMAT_INDEX8);
    SDLTest_AssertCheck(indexed_surface != NULL,
        "SDL_CreateSurface(SDL_PIXELFORMAT_INDEX8) must succeed");
    if (indexed_surface) {
        if (rw) {
            Sint64 position;

            SDL_IOStream *dyn_io = SDL_IOFromDynamicMem();
            SDLTest_AssertPass("About to call IMG_SaveTyped_IO(\"%s\")", format->name);
            result = IMG_SaveTyped_IO(indexed_surface, dyn_io, false, format->name);
            SDLTest_Assert(!result, "Calling IMG_SaveTyped_IO of an indexed surface without palette should return false (actual=%d)", result);
            position = SDL_TellIO(dyn_io) ;
            SDLTest_AssertCheck(position == 0, "Nothing has been written to IO stream (position=%" SDL_PRIs64 ")", position);
            SDL_CloseIO(dyn_io);
        } else {
            char indexed_filename[64] = { 0 };
            SDL_snprintf(indexed_filename, sizeof(indexed_filename),
                         "save%s_index.%s",
                         rw ? "Rwops" : "",
                         format->name);
            SDL_RemovePath(indexed_filename);
            SDLTest_AssertCheck(!SDL_GetPathInfo(indexed_filename, NULL), "\"%s\" should not exist BEFORE test", indexed_filename);
            SDLTest_AssertPass("About to call IMG_Save(\"%s\")", indexed_filename);
            result = IMG_Save(indexed_surface, indexed_filename);
            SDLTest_Assert(!result, "Calling IMG_Save of an indexed surface without palette should return false (actual=%d)", result);
            SDLTest_AssertCheck(!SDL_GetPathInfo(indexed_filename, NULL), "\"%s\" should not exist AFTER test", indexed_filename);
        }
    }

out:
    if (surface != NULL) {
        SDL_DestroySurface(surface);
    }
    if (indexed_surface != NULL) {
        SDL_DestroySurface(indexed_surface);
    }
    if (reference != NULL) {
        SDL_DestroySurface(reference);
    }
    if (refFilename != NULL) {
        SDL_free(refFilename);
    }
}

static void
FormatTest(const Format *format)
{
    bool forced;
    char envVar[64] = { 0 };

    SDL_snprintf(envVar, sizeof(envVar), "SDL_IMAGE_TEST_REQUIRE_LOAD_%s",
                 format->name);

    forced = GetStringBoolean(SDL_getenv(envVar), false);
    if (forced) {
        SDLTest_AssertCheck(format->canLoad,
                            "%s loading should be enabled", format->name);
    }

    if (format->canLoad || forced) {
        SDLTest_Log("Testing ability to load format %s", format->name);

        if (SDL_strcmp(format->name, "SVG-sized") == 0) {
            FormatLoadTest(format, LOAD_SIZED);
        } else {
            FormatLoadTest(format, LOAD_CONVENIENCE);

            if (SDL_strcmp(format->name, "TGA") == 0) {
                SDLTest_Log("SKIP: Recognising %s by magic number is not supported", format->name);
            } else {
                FormatLoadTest(format, LOAD_IO);
            }

            FormatLoadTest(format, LOAD_TYPED_IO);

            if (format->loadFunction != NULL) {
                FormatLoadTest(format, LOAD_FORMAT_SPECIFIC);
            }
        }
    } else {
        SDLTest_Log("Format %s is not supported", format->name);
    }

    SDL_snprintf(envVar, sizeof(envVar), "SDL_IMAGE_TEST_REQUIRE_SAVE_%s",
                 format->name);

    forced = GetStringBoolean(SDL_getenv(envVar), false);
    if (forced) {
        SDLTest_AssertCheck(format->canSave,
                            "%s saving should be enabled", format->name);
    }

    if (format->canSave || forced) {
        SDLTest_Log("Testing ability to save format %s", format->name);
        FormatSaveTest(format, false);
        FormatSaveTest(format, true);
    } else {
        SDLTest_Log("Saving format %s is not supported", format->name);
    }
}

static int SDLCALL
TestFormats(void *arg)
{
    size_t i;
    (void)arg;

    for (i = 0; i < SDL_arraysize(formats); i++) {
        FormatTest(&formats[i]);
    }

    return TEST_COMPLETED;
}

#if defined(LOAD_BMP)

static const IconSize multiSizes[] = {
    { 16, 16 },
    { 32, 32 },
    { 48, 48 },
};

/* Every embedded image that can actually be decoded should be handed to the
 * caller as part of one load, best version per size.
 */
static void
TestIconSizeList(void)
{
    SDL_Surface *icon = LoadIconTestFile("icon-multi.ico");
    SDL_Surface *generic = NULL;
    char *filename;
    int i, j;

    if (icon == NULL) {
        return;
    }

    CheckIconSizeList(icon, multiSizes, SDL_arraysize(multiSizes), "icon-multi.ico");
    CheckIconArtwork(icon, "icon-multi.ico");

    /* The duplicate 16x16 entry is a checkerboard; only the 4bpp copy, which
     * carries the red interior, should have survived. */
    CheckIconPixel(GetIconImage(icon, 16, 16), 1, 1, 255, 0, 0, 255, "icon-multi.ico");
    CheckIconPixel(GetIconImage(icon, 16, 16), 2, 2, 255, 0, 0, 255, "icon-multi.ico");

    /* The same image must not be returned for two different sizes. */
    for (i = 0; i < (int)SDL_arraysize(multiSizes); ++i) {
        SDL_Surface *image = GetIconImage(icon, multiSizes[i].w, multiSizes[i].h);
        int shared = 0;

        for (j = 0; j < (int)SDL_arraysize(multiSizes); ++j) {
            if (j != i && image != NULL && GetIconImage(icon, multiSizes[j].w, multiSizes[j].h) == image) {
                ++shared;
            }
        }
        SDLTest_AssertCheck(shared == 0,
                            "icon-multi.ico: the %dx%d image should not also stand in for another size",
                            multiSizes[i].w, multiSizes[i].h);
    }

    /* The same set has to come out of the generic loader, since that is what a
     * caller caching one load will use. */
    filename = GetTestFilename(TEST_FILE_DIST, "icon-multi.ico");
    if (SDLTest_AssertCheck(filename != NULL,
                            "Building filename for the generic load should succeed (%s)",
                            SDL_GetError())) {
        SDLTest_AssertPass("About to call IMG_Load(\"%s\")", filename);
        generic = IMG_Load(filename);
        if (SDLTest_AssertCheck(generic != NULL,
                                "Loading %s through IMG_Load should succeed (%s)",
                                filename, SDL_GetError())) {
            CheckIconSizeList(generic, multiSizes, SDL_arraysize(multiSizes), "icon-multi.ico via IMG_Load");

            for (i = 0; i < (int)SDL_arraysize(multiSizes); ++i) {
                char description[64];

                SDL_snprintf(description, sizeof(description),
                             "icon-multi.ico via IMG_Load vs IMG_LoadICO_IO at %dx%d",
                             multiSizes[i].w, multiSizes[i].h);
                CompareIconImages(GetIconImage(generic, multiSizes[i].w, multiSizes[i].h),
                                  GetIconImage(icon, multiSizes[i].w, multiSizes[i].h),
                                  description);
            }
            SDL_DestroySurface(generic);
        }
        SDL_free(filename);
    }

    SDL_DestroySurface(icon);
}

/* Moving the same icon around in the package, or reordering the candidates in
 * its directory, must not change which artwork is delivered for a size, and
 * the edge transparency must match as well.
 */
static void
TestIconOrdering(void)
{
    SDL_Surface *multi = LoadIconTestFile("icon-multi.ico");
    SDL_Surface *reordered = LoadIconTestFile("icon-reordered.ico");
    SDL_Surface *relocated = NULL;
    char *filename;
    void *data = NULL;
    size_t size = 0;
    const size_t prefix = 37;
    Uint8 *buffer = NULL;
    SDL_IOStream *src = NULL;
    int i;

    if (multi == NULL || reordered == NULL) {
        SDL_DestroySurface(multi);
        SDL_DestroySurface(reordered);
        return;
    }

    CheckIconSizeList(reordered, multiSizes, SDL_arraysize(multiSizes), "icon-reordered.ico");

    for (i = 0; i < (int)SDL_arraysize(multiSizes); ++i) {
        SDL_Surface *image = GetIconImage(multi, multiSizes[i].w, multiSizes[i].h);
        SDL_Surface *reordered_image = GetIconImage(reordered, multiSizes[i].w, multiSizes[i].h);
        char description[64];

        SDL_snprintf(description, sizeof(description),
                     "icon-reordered.ico vs icon-multi.ico at %dx%d",
                     multiSizes[i].w, multiSizes[i].h);
        CompareIconImages(reordered_image, image, description);
    }

    /* The reordering also moves the payloads in the stream, so the alpha at
     * the edges of the PNG-free sizes still has to come out the same. */
    CheckIconArtwork(reordered, "icon-reordered.ico");

    /* Now put the same icon at a different place in a stream, the way it
     * would sit somewhere inside a package. */
    filename = GetTestFilename(TEST_FILE_DIST, "icon-multi.ico");
    if (SDLTest_AssertCheck(filename != NULL,
                            "Building filename for the relocated icon should succeed (%s)",
                            SDL_GetError())) {
        data = SDL_LoadFile(filename, &size);
        SDLTest_AssertCheck(data != NULL,
                            "Loading %s for the relocation should succeed (%s)",
                            filename, SDL_GetError());
        SDL_free(filename);
    }

    if (data != NULL) {
        buffer = (Uint8 *)SDL_malloc(prefix + size);
        if (SDLTest_AssertCheck(buffer != NULL,
                                "Allocating the relocation buffer should succeed (%s)",
                                SDL_GetError())) {
            SDL_memset(buffer, 0x5a, prefix);
            SDL_memcpy(buffer + prefix, data, size);

            src = SDL_IOFromConstMem(buffer, prefix + size);
            if (SDLTest_AssertCheck(src != NULL,
                                    "Creating the relocation stream should succeed (%s)",
                                    SDL_GetError()) &&
                SDLTest_AssertCheck(SDL_SeekIO(src, (Sint64)prefix, SDL_IO_SEEK_SET) >= 0,
                                    "Seeking to the relocated icon should succeed (%s)",
                                    SDL_GetError())) {
                relocated = IMG_LoadICO_IO(src);
                SDLTest_AssertCheck(relocated != NULL,
                                    "Loading the relocated icon should succeed (%s)",
                                    SDL_GetError());
            }

            if (relocated != NULL) {
                CheckIconSizeList(relocated, multiSizes, SDL_arraysize(multiSizes), "relocated icon");

                for (i = 0; i < (int)SDL_arraysize(multiSizes); ++i) {
                    char description[64];

                    SDL_snprintf(description, sizeof(description),
                                 "relocated icon vs icon-multi.ico at %dx%d",
                                 multiSizes[i].w, multiSizes[i].h);
                    CompareIconImages(GetIconImage(relocated, multiSizes[i].w, multiSizes[i].h),
                                      GetIconImage(multi, multiSizes[i].w, multiSizes[i].h),
                                      description);
                }
                SDL_DestroySurface(relocated);
            }
            SDL_CloseIO(src);
        }
    }

    SDL_free(buffer);
    SDL_free(data);
    SDL_DestroySurface(multi);
    SDL_DestroySurface(reordered);
}

#if (USING_IMAGEIO && defined(PNG_USES_IMAGEIO)) || defined(SDL_IMAGE_USE_WIC_BACKEND) || defined(LOAD_PNG)
/* An embedded PNG follows the PNG compositing rules, an embedded bitmap keeps
 * its AND mask, and both can live in the same icon.
 */
static void
TestIconEmbeddedPNG(void)
{
    static const IconSize sizes[] = {
        { 16, 16 },
        { 64, 64 },
    };
    SDL_Surface *icon = LoadIconTestFile("icon-png.ico");
    SDL_Surface *image;

    if (icon == NULL) {
        return;
    }

    CheckIconSizeList(icon, sizes, SDL_arraysize(sizes), "icon-png.ico");

    image = GetIconImage(icon, 16, 16);
    if (SDLTest_AssertCheck(image != NULL, "icon-png.ico: the 16x16 bitmap image should be present")) {
        /* Transparent through the AND mask, even though the bitmap is opaque. */
        CheckIconPixel(image, 0, 0, 0, 0, 0, 0, "icon-png.ico");
        CheckIconPixel(image, 8, 8, 255, 0, 0, 255, "icon-png.ico");
    }

    image = GetIconImage(icon, 64, 64);
    if (SDLTest_AssertCheck(image != NULL, "icon-png.ico: the 64x64 PNG image should be present")) {
        /* The PNG carries its own alpha, with no AND mask involved. */
        CheckIconPixel(image, 0, 0, 0, 0, 0, 0, "icon-png.ico");
        CheckIconPixel(image, 3, 3, 0, 255, 255, 0, "icon-png.ico");
        CheckIconPixel(image, 4, 4, 0, 255, 255, 128, "icon-png.ico");
        CheckIconPixel(image, 32, 32, 0, 255, 255, 255, "icon-png.ico");
    }

    SDL_DestroySurface(icon);
}
#endif /* PNG loading available */

/* Unrecognised directory entries are passed over in favour of valid
 * candidates, and every delivered image is sized by what it actually decodes
 * to rather than by what the directory claims.
 */
static void
TestIconInvalidEntries(void)
{
    static const IconSize sizes[] = {
        { 16, 16 },
        { 24, 24 },
    };
    SDL_Surface *icon = LoadIconTestFile("icon-invalid.ico");
    SDL_Surface *image;

    if (icon == NULL) {
        return;
    }

    CheckIconSizeList(icon, sizes, SDL_arraysize(sizes), "icon-invalid.ico");

    image = GetIconImage(icon, 16, 16);
    if (SDLTest_AssertCheck(image != NULL,
                            "icon-invalid.ico: the 16x16 image should be present even though its directory entry claims 32x32")) {
        CheckIconPixel(image, 0, 0, 255, 0, 0, 255, "icon-invalid.ico");
        CheckIconPixel(image, 8, 8, 255, 0, 0, 255, "icon-invalid.ico");
    }

    image = GetIconImage(icon, 24, 24);
    if (SDLTest_AssertCheck(image != NULL,
                            "icon-invalid.ico: the 24x24 image should be present even though its directory entry claims 256x256")) {
        CheckIconPixel(image, 0, 0, 0, 0, 0, 0, "icon-invalid.ico");
        CheckIconPixel(image, 12, 12, 128, 0, 128, 255, "icon-invalid.ico");
    }

    SDL_DestroySurface(icon);
}

/* A load that gets as far as restoring pixels and then fails must throw the
 * whole result away and rewind the borrowed stream to where this icon began.
 * An icon loaded earlier stays usable on its own terms.
 */
static void
TestIconFailedRestore(void)
{
    SDL_Surface *good = LoadIconTestFile("icon-multi.ico");
    char *filename;
    void *truncated = NULL;
    size_t truncated_size = 0;
    Uint8 *buffer;
    const size_t prefix = 16;
    SDL_IOStream *src = NULL;
    SDL_Surface *surface = NULL;
    SDL_Surface **images;
    int count = 0;
    size_t i;

    if (good == NULL) {
        return;
    }

    filename = GetTestFilename(TEST_FILE_DIST, "icon-truncated.ico");
    if (!SDLTest_AssertCheck(filename != NULL,
                             "Building filename for the truncated icon should succeed (%s)",
                             SDL_GetError())) {
        SDL_DestroySurface(good);
        return;
    }
    truncated = SDL_LoadFile(filename, &truncated_size);
    SDLTest_AssertCheck(truncated != NULL,
                        "Loading %s should succeed (%s)",
                        filename, SDL_GetError());
    SDL_free(filename);
    if (truncated == NULL) {
        SDL_DestroySurface(good);
        return;
    }

    /* Put the icon some way into the stream, so that the rewind has to go to
     * the icon's own start and not to the start of the stream. */
    buffer = (Uint8 *)SDL_malloc(prefix + truncated_size);
    if (!SDLTest_AssertCheck(buffer != NULL, "Allocating the stream buffer should succeed (%s)", SDL_GetError())) {
        SDL_free(truncated);
        SDL_DestroySurface(good);
        return;
    }
    SDL_memset(buffer, 0x7f, prefix);
    SDL_memcpy(buffer + prefix, truncated, truncated_size);
    SDL_free(truncated);

    src = SDL_IOFromConstMem(buffer, prefix + truncated_size);
    if (SDLTest_AssertCheck(src != NULL,
                            "Creating the stream should succeed (%s)",
                            SDL_GetError()) &&
        SDLTest_AssertCheck(SDL_SeekIO(src, (Sint64)prefix, SDL_IO_SEEK_SET) >= 0,
                            "Seeking to the icon start should succeed (%s)",
                            SDL_GetError())) {
        Sint64 position;

        SDL_ClearError();
        SDLTest_AssertPass("About to call IMG_LoadICO_IO() on an icon whose second image cannot be restored");
        surface = IMG_LoadICO_IO(src);

        SDLTest_AssertCheck(surface == NULL,
                            "Loading an icon whose selected image cannot be restored should fail");
        SDL_DestroySurface(surface);

        position = SDL_TellIO(src);
        SDLTest_AssertCheck(position == (Sint64)prefix,
                            "The stream should be back at the icon start (%" SDL_PRIs64 "), got %" SDL_PRIs64,
                            (Sint64)prefix, position);

        /* The failed load must not have disturbed the icon loaded before it. */
        CheckIconSizeList(good, multiSizes, SDL_arraysize(multiSizes), "icon loaded before the failure");
        CheckIconArtwork(good, "icon loaded before the failure");

        images = SDL_GetSurfaceImages(good, &count);
        if (SDLTest_AssertCheck(images != NULL,
                                "The earlier icon should still hand out its image list (%s)",
                                SDL_GetError())) {
            for (i = 0; i < (size_t)count; ++i) {
                SDLTest_AssertCheck(images[i] != NULL,
                                    "The earlier icon should not have gained a NULL image");
            }
            SDL_free(images);
        }
    }

    SDL_CloseIO(src);
    SDL_free(buffer);
    SDL_DestroySurface(good);
}

static int SDLCALL
TestIcons(void *arg)
{
    (void)arg;

    SDLTest_Log("Testing multi-resolution ICO loading");

    TestIconSizeList();
    TestIconOrdering();
#if (USING_IMAGEIO && defined(PNG_USES_IMAGEIO)) || defined(SDL_IMAGE_USE_WIC_BACKEND) || defined(LOAD_PNG)
    TestIconEmbeddedPNG();
#endif
    TestIconInvalidEntries();
    TestIconFailedRestore();

    return TEST_COMPLETED;
}

#else

static int SDLCALL
TestIcons(void *arg)
{
    (void)arg;

    SDLTest_Log("SKIP: ICO loading is not supported");
    return TEST_SKIPPED;
}

#endif /* LOAD_BMP */

static const SDLTest_TestCaseReference formatsTestCase = {
    TestFormats, "Images", "Load and save various image formats", TEST_ENABLED
};

static const SDLTest_TestCaseReference iconsTestCase = {
    TestIcons, "Icons", "Load a multi-resolution ICO as one set of images", TEST_ENABLED
};

static const SDLTest_TestCaseReference *testCases[] =  {
    &formatsTestCase,
    &iconsTestCase,
    NULL
};
static SDLTest_TestSuiteReference testSuite = {
    "img",
    NULL,
    testCases,
    NULL
};
static SDLTest_TestSuiteReference *testSuites[] =  {
    &testSuite,
    NULL
};

int
main(int argc, char *argv[])
{
    int result;
    int i, done;
    SDL_Event event;
    SDLTest_TestSuiteRunner *runner;

    /* Initialize test framework */
    state = SDLTest_CommonCreateState(argv, SDL_INIT_VIDEO);
    if (!state) {
        return 1;
    }

    runner = SDLTest_CreateTestSuiteRunner(state, testSuites);

    if (!SDLTest_CommonDefaultArgs(state, argc, argv)) {
        return 1;
    }

    /* Initialize common state */
    if (!SDLTest_CommonInit(state)) {
        goto failure;
    }

    /* Create the windows, initialize the renderers */
    for (i = 0; i < state->num_windows; ++i) {
        SDL_Renderer *renderer = state->renderers[i];
        SDL_SetRenderDrawColor(renderer, 0xFF, 0xFF, 0xFF, 0xFF);
        SDL_RenderClear(renderer);
    }

    /* Call Harness */
    result = SDLTest_ExecuteTestSuiteRunner(runner);

    /* Empty event queue */
    done = 0;
    for (i=0; i<100; i++)  {
      while (SDL_PollEvent(&event)) {
        SDLTest_CommonEvent(state, &event, &done);
      }
      SDL_Delay(10);
    }

    /* Shutdown everything */
    SDLTest_CommonQuit(state);
    return result;
failure:
    SDLTest_CommonQuit(state);
    return 1;
}
