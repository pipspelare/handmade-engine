/* Texture loading, tested against generated TGA files.
 *
 * The files are written by the test itself rather than checked in, so each case
 * states exactly which header byte it is testing and there is no binary blob in
 * the repo that can drift from what the loader expects.
 *
 * The cases that matter are the ones where a loader silently produces a
 * plausible looking but wrong image: the BGR/BGR swap, the vertical flip, and
 * alpha handling. A checkerboard with distinct corner colours catches all
 * three, because any of them wrong moves the corners.
 */
#include "types.h"
#include "texture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

static void check(bool cond, const char *what) {
    printf("  %-52s %s\n", what, cond ? "PASS" : "FAIL");
    if (!cond) failures++;
}

/* Write a TGA. top_down and bgr pick which header bits to set, which is what
   the loader is supposed to honour. */
static void write_tga(const char *path, uint32 w, uint32 h, uint8 bpp,
                      bool top_down, bool bgr, uint8 alpha) {
    FILE *f = fopen(path, "wb");
    if (!f) {printf("  cannot write %s\n", path); failures++; return;}

    uint8 id_len = 0, cmap_type = 0, image_type = 2;
    uint8 cmap_first[2] = {0,0}, cmap_len[2] = {0,0}, cmap_bits = 0;
    /* origin comes BEFORE width and height in the TGA header */
    uint8 origin[4] = {0,0,0,0};
    uint8 wh[4] = {(uint8)(w & 0xff), (uint8)(w >> 8),
                   (uint8)(h & 0xff), (uint8)(h >> 8)};
    /* descriptor bit 5 = top-down, bit 4 = left-to-right.
       bit 4 SET means the bytes are stored blue-first (BGR). */
    uint8 desc = (uint8)((top_down ? 0x20 : 0) | (bgr ? 0x10 : 0x00));
    uint8 bpp_byte = bpp;

    fwrite(&id_len,1,1,f); fwrite(&cmap_type,1,1,f); fwrite(&image_type,1,1,f);
    fwrite(cmap_first,1,2,f); fwrite(cmap_len,1,2,f); fwrite(&cmap_bits,1,1,f);
    fwrite(origin,1,4,f);
    fwrite(wh,1,4,f); fwrite(&bpp_byte,1,1,f); fwrite(&desc,1,1,f);

    /* Corners are coloured by the row they land on AFTER the loader has
       normalised the order, so the assertions below can name the image corner
       they mean. top_left / top_right / bottom_left / bottom_right describe the
       decoded image, not the file layout. */
    uint8 corner[4][3] = {{255,0,0},{0,255,0},{0,0,255},{255,255,255}};

    for (uint32 fy = 0; fy < h; ++fy) {
        /* decoded row this file row becomes */
        uint32 dy = top_down ? fy : (h - 1 - fy);
        for (uint32 x = 0; x < w; ++x) {
            uint8 rgb[3] = {80,80,80};
            if (x == 0 && dy == 0)          memcpy(rgb, corner[0], 3);
            if (x == w-1 && dy == 0)        memcpy(rgb, corner[1], 3);
            if (x == 0 && dy == h-1)        memcpy(rgb, corner[2], 3);
            if (x == w-1 && dy == h-1)      memcpy(rgb, corner[3], 3);

            if (bgr) { uint8 t = rgb[0]; rgb[0] = rgb[2]; rgb[2] = t; }

            fwrite(rgb, 1, 3, f);
            if (bpp == 32) fwrite(&alpha, 1, 1, f);
        }
    }
    fclose(f);
}

static uint8 *at(const texture_image *t, uint32 x, uint32 y) {
    return t->pixels + ((size_t)y * t->width + x) * 4;
}

int main(void) {
    char err[256];

    /* --- 24 bit, bottom-up (the TGA default), BGR order --- */
    printf("24bpp bottom-up BGR\n");
    write_tga("/tmp/opencode/t_default.tga", 4, 4, 24, false, true, 255);
    texture_image t = {};
    bool loaded = tga_load("/tmp/opencode/t_default.tga", &t, err, sizeof err);
    check(loaded, "loads");
    if (loaded) {
        check(t.width == 4 && t.height == 4, "reports 4x4");
        check(t.pixels != NULL, "has pixels");
        /* bottom-up in the file, so the decoder has to flip it. The corners are
           named as they appear in the decoded image. */
        check(at(&t,3,0)[0] == 0   && at(&t,3,0)[1] == 255, "top-right is green");
        check(at(&t,0,0)[2] == 255 && at(&t,0,0)[0] == 0,   "top-left is blue");
        check(at(&t,3,3)[0] == 255 && at(&t,3,3)[1] == 255, "bottom-right is white");
        check(at(&t,0,0)[3] == 255, "24bpp alpha is opaque");
        texture_free(&t);
    }

    /* --- 24 bit, top-down --- */
    printf("\n24bpp top-down BGR\n");
    write_tga("/tmp/opencode/t_topdown.tga", 4, 4, 24, true, true, 255);
    loaded = tga_load("/tmp/opencode/t_topdown.tga", &t, err, sizeof err);
    check(loaded, "loads");
    if (loaded) {
        /* decoded image must be identical to the bottom-up case: the header
           bit only says which end the rows were stored from */
        check(at(&t,0,0)[2] == 255, "top-left is blue");
        check(at(&t,0,0)[0] == 0,   "top-left is not red");
        check(at(&t,3,0)[1] == 255, "top-right is green");
        texture_free(&t);
    }

    /* --- 24 bit, RGB not BGR --- */
    printf("\n24bpp bottom-up RGB\n");
    write_tga("/tmp/opencode/t_rgb.tga", 4, 4, 24, false, false, 255);
    loaded = tga_load("/tmp/opencode/t_rgb.tga", &t, err, sizeof err);
    check(loaded, "loads");
    if (loaded) {
        check(at(&t,0,0)[2] == 255 && at(&t,0,0)[0] == 0, "top-left is blue (no swap)");
        texture_free(&t);
    }

    /* --- 32 bit alpha --- */
    printf("\n32bpp alpha\n");
    write_tga("/tmp/opencode/t32.tga", 4, 4, 32, false, true, 77);
    loaded = tga_load("/tmp/opencode/t32.tga", &t, err, sizeof err);
    check(loaded, "loads");
    if (loaded) {
        check(at(&t,0,0)[3] == 77, "alpha channel carried through");
        texture_free(&t);
    }

    /* --- non square, to catch a transposed width/height --- */
    printf("\nnon-square 8x2\n");
    write_tga("/tmp/opencode/twide.tga", 8, 2, 24, false, true, 255);
    loaded = tga_load("/tmp/opencode/twide.tga", &t, err, sizeof err);
    check(loaded, "loads");
    if (loaded) {
        check(t.width == 8 && t.height == 2, "width and height are not swapped");
        texture_free(&t);
    }

    /* --- rejections: each must fail with a reason, not crash or lie --- */
    printf("\nrejections\n");
    check(!tga_load("/tmp/opencode/does_not_exist.tga", &t, err, sizeof err),
          "missing file refused");
    check(err[0] != '\0', "missing file explains itself");
    printf("      message: %s\n", err);

    {
        /* image type 10 is RLE, which the loader does not support.
           The header must be otherwise valid, so the refusal comes from the
           compression check rather than from a parse error, or the RLE
           rejection path is never actually exercised. */
        FILE *f = fopen("/tmp/opencode/t_rle.tga", "wb");
        uint8 hdr[18] = {0, 0, 10,        /* type 10 = RLE true colour */
                         0,0, 0,0, 0,    /* no colour map */
                         0,0, 0,0,      /* x/y origin, before width */
                         2,0, 2,0,      /* 2x2 */
                         24, 0x20};     /* 24bpp, top-down */
        fwrite(hdr,1,18,f);
        fputc(0x80, f); fputc(0, f); fputc(0, f); fputc(0, f);
        fclose(f);
        check(!tga_load("/tmp/opencode/t_rle.tga", &t, err, sizeof err),
              "RLE refused rather than mis-decoded");
        printf("      message: %s\n", err);
    }
    {
        /* 16 bit per pixel, not supported */
        FILE *f = fopen("/tmp/opencode/t16.tga", "wb");
        uint8 hdr[18] = {0,0,2, 0,0,0,0, 0,0,0,0, 2,0, 2,0, 16, 0x20};
        fwrite(hdr,1,18,f);
        fputc(0,f);fputc(0,f);fputc(0,f);fputc(0,f);fputc(0,f);fputc(0,f);
        fclose(f);
        check(!tga_load("/tmp/opencode/t16.tga", &t, err, sizeof err),
              "16bpp refused");
        printf("      message: %s\n", err);
    }
    {
        FILE *f = fopen("/tmp/opencode/t_trunc.tga", "wb");
        uint8 hdr[18] = {0,0,2, 0,0,0,0, 0,0,0,0, 64,0, 64,0, 24, 0x20};
        fwrite(hdr,1,18,f);
        fputc(0,f);   /* one pixel of a 4096 pixel image */
        fclose(f);
        check(!tga_load("/tmp/opencode/t_trunc.tga", &t, err, sizeof err),
              "truncated pixel data refused");
        printf("      message: %s\n", err);
    }

    /* --- sampling --- */
    printf("\nsampling\n");
    write_tga("/tmp/opencode/t_sample.tga", 4, 4, 24, true, true, 255);
    loaded = tga_load("/tmp/opencode/t_sample.tga", &t, err, sizeof err);
    check(loaded, "loads");
    if (loaded) {
        uint8 px[4];

        /* v=0 is the TOP of the image, matching the GLSL convention the
           GPU path uses, so the two agree on what a texture coordinate means. */
        texture_sample_nearest(&t, 0.0f, 0.0f, px);
        check(px[0] == 255 && px[1] == 0 && px[2] == 0,
              "u=0 v=0 is the top-left red pixel");

        /* u=1.0 wraps to u=0.0, which is the LEFT edge, so the right
           column is reached just below it at 0.999. */
        texture_sample_nearest(&t, 0.999f, 1.0f, px);
        check(px[0] == 255 && px[1] == 255 && px[2] == 255,
              "u=0.999 v=1 is the bottom-right white pixel");

        /* wrapping is exactly one period, so 2.0 must equal 0.0 */
        texture_sample_nearest(&t, 2.0f, 0.0f, px);
        check(px[0] == 255 && px[1] == 0 && px[2] == 0,
              "u=2.0 wraps to u=0.0 exactly");

        /* u=2 wraps to u=0, which is the left edge at the top row */
        texture_sample_nearest(&t, 2.0f, 0.0f, px);
        check(px[0] == 255 && px[1] == 0 && px[2] == 0,
              "u=2 v=0 is the top-left red pixel again");

        texture_sample_nearest(&t, -1.0f, -1.0f, px);
        check(px[0] == 255 && px[1] == 0 && px[2] == 0,
              "negative coords wrap to the same corner");

        /* out of range must clamp, not read past the end */
        texture_sample_nearest(&t, 99.0f, -99.0f, px);
        check(px[3] == 255, "out of range sample stays in bounds");

        /* a null image must not crash the panel */
        texture_image none = {};
        texture_sample_nearest(&none, 0.5f, 0.5f, px);
        check(px[0] == 0 && px[3] == 255, "null texture samples as opaque black");

        texture_free(&t);
    }

    /* --- free is idempotent and clears the struct --- */
    printf("\nlifetime\n");
    write_tga("/tmp/opencode/t_free.tga", 4, 4, 24, false, true, 255);
    loaded = tga_load("/tmp/opencode/t_free.tga", &t, err, sizeof err);
    if (loaded) {
        texture_free(&t);
        check(t.pixels == NULL && t.width == 0 && t.height == 0, "free clears the struct");
        texture_free(&t);
        check(true, "free twice does not crash");
    }

    printf("\nVERDICT: %s\n", failures == 0
        ? "texture loading is correct"
        : "TEXTURE LOADING IS WRONG");
    return failures != 0;
}