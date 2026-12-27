/* TGA reader for the data directory.
 *
 * Uncompressed 24 and 32 bit true colour only, which is all that is needed for
 * hand made or exported textures and keeps the loader free of dependencies. TGA
 * rather than PNG because PNG needs zlib, and the project deliberately links
 * nothing beyond X11, Vulkan, math and ALSA.
 *
 * RLE compressed files are rejected with a clear message rather than decoded
 * badly: a silently wrong image is much harder to diagnose than a refused one.
 */
#include "texture.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <math.h>

static bool tga_read_u8(FILE *f, uint8 *out) {
    int c = fgetc(f);
    if (c == EOF) {return false;}
    *out = (uint8)c;
    return true;
}

static bool tga_read_u16(FILE *f, uint16 *out) {
    uint8 lo, hi;
    if (!tga_read_u8(f, &lo)) {return false;}
    if (!tga_read_u8(f, &hi)) {return false;}
    *out = (uint16)(lo | (hi << 8));
    return true;
}



/* Colour and pixel order, keyed off the TGA descriptor byte. Bit 4 is the
   left to right flag and bit 5 is top to bottom. */
static void tga_decode_origin(uint8 descriptor, bool *out_top_down, bool *out_bgr) {
    *out_top_down = (descriptor & 0x20) != 0;
    *out_bgr      = (descriptor & 0x10) == 0;
}

bool tga_load(const char *path, texture_image *out, char *err, int err_len) {

    if (err && err_len > 0) {err[0] = '\0';}

    FILE *f = fopen(path, "rb");
    if (!f) {
        if (err) snprintf(err, (size_t)err_len, "cannot open %s", path);
        return false;
    }

    uint8 id_len, cmap_type, image_type;
    uint8 cmap_bits;
    uint16 cmap_first, cmap_len;
    uint16 width = 0, height = 0;
    uint8 bpp = 0, descriptor = 0;

    /* Header field order is fixed by the format and the origin fields sit
       BEFORE width and height, not after the descriptor. Reading them at the
       end shifts everything and yields nonsense dimensions (a 4x4 image comes
       out 8216 wide) while still looking like a plausible parse, which is the
       worst kind of loader bug: files "load" and come out wrong.

       Full order: id_len, cmap_type, image_type, cmap_first, cmap_len,
       cmap_bits, x_origin, y_origin, width, height, bpp, descriptor. */
    uint16 x_origin, y_origin;

    bool ok = tga_read_u8(f, &id_len) && tga_read_u8(f, &cmap_type) &&
              tga_read_u8(f, &image_type) &&
              tga_read_u16(f, &cmap_first) && tga_read_u16(f, &cmap_len) &&
              tga_read_u8(f, &cmap_bits) &&
              tga_read_u16(f, &x_origin) && tga_read_u16(f, &y_origin) &&
              tga_read_u16(f, &width) && tga_read_u16(f, &height) &&
              tga_read_u8(f, &bpp) && tga_read_u8(f, &descriptor);

    if (!ok || width == 0 || height == 0) {
        if (err) snprintf(err, (size_t)err_len, "%s: truncated header", path);
        fclose(f);
        return false;
    }

    if (image_type == 9 || image_type == 10) {
        if (err) snprintf(err, (size_t)err_len,
                          "%s: RLE compressed TGA is not supported", path);
        fclose(f);
        return false;
    }
    if (image_type != 2) {
        if (err) snprintf(err, (size_t)err_len,
                          "%s: only uncompressed true colour (type 2) is supported",
                          path);
        fclose(f);
        return false;
    }
    if (bpp != 24 && bpp != 32) {
        if (err) snprintf(err, (size_t)err_len,
                          "%s: %u bits per pixel is not supported, need 24 or 32",
                          path, (unsigned)bpp);
        fclose(f);
        return false;
    }

    /* skip any colour map and the image id field */
    if (cmap_type == 1 && cmap_len > 0) {
        long entry_bytes = (long)((cmap_bits + 7) / 8);
        if (fseek(f, entry_bytes * (long)cmap_len, SEEK_CUR) != 0) {
            if (err) snprintf(err, (size_t)err_len, "%s: truncated colour map", path);
            fclose(f);
            return false;
        }
    }
    if (id_len > 0 && fseek(f, id_len, SEEK_CUR) != 0) {
        if (err) snprintf(err, (size_t)err_len, "%s: truncated image id", path);
        fclose(f);
        return false;
    }

    uint32 bytes_per_pixel = bpp / 8;
    size_t pixels = (size_t)width * (size_t)height;
    uint8 *raw = (uint8 *)malloc(pixels * bytes_per_pixel);
    if (!raw) {
        if (err) snprintf(err, (size_t)err_len, "%s: out of memory", path);
        fclose(f);
        return false;
    }
    if (fread(raw, bytes_per_pixel, pixels, f) != pixels) {
        if (err) snprintf(err, (size_t)err_len, "%s: truncated pixel data", path);
        free(raw);
        fclose(f);
        return false;
    }
    fclose(f);

    /* Expand to RGBA in one pass, applying the row flip here so nothing
       downstream has to think about TGA row order again.
     
     * TGA stores rows in file order. The descriptor's bit 5 says whether the
     * first row is the top (top-down) or the bottom (bottom-up, the default).
     * Output row 0 is always the top, so the mapping is: file row f lands on
     * output row f when top-down, and on height-1-f when bottom-up. */
    uint8 *rgba = (uint8 *)malloc(pixels * 4);
    if (!rgba) {
        if (err) snprintf(err, (size_t)err_len, "%s: out of memory", path);
        free(raw);
        return false;
    }

    bool top_down, bgr;
    tga_decode_origin(descriptor, &top_down, &bgr);

    for (uint32 fy = 0; fy < height; ++fy) {
        uint32 y = top_down ? fy : (height - 1 - fy);
        for (uint32 x = 0; x < width; ++x) {
            const uint8 *src = raw + ((size_t)fy * width + x) * bytes_per_pixel;
            uint8 *dst = rgba + ((size_t)y * width + x) * 4;

            dst[0] = bgr ? src[2] : src[0];
            dst[1] = src[1];
            dst[2] = bgr ? src[0] : src[2];
            dst[3] = bytes_per_pixel == 4 ? src[3] : 255;
        }
    }

    free(raw);

    out->pixels = rgba;
    out->width  = width;
    out->height = height;
    return true;
}

void texture_free(texture_image *tex) {
    if (!tex) {return;}
    free(tex->pixels);
    tex->pixels = NULL;
    tex->width = 0;
    tex->height = 0;
}

/* Nearest neighbour sample with wrapping, which is what the panel wants for
   thumbnail previews: no mip chain and no filtering, so what you see in the
   panel is exactly what the pixels are. */
void texture_sample_nearest(const texture_image *tex, real32 u, real32 v,
                            uint8 *out_rgba) {

    if (!tex || !tex->pixels || tex->width == 0 || tex->height == 0) {
        out_rgba[0] = out_rgba[1] = out_rgba[2] = 0;
        out_rgba[3] = 255;
        return;
    }

    real32 wrapped_u = u - floorf(u);
    real32 wrapped_v = v - floorf(v);

    int x = (int)(wrapped_u * (real32)tex->width);
    int y = (int)((1.0f - wrapped_v) * (real32)tex->height);

    if (x < 0) {x = 0;}
    if (y < 0) {y = 0;}
    if (x >= (int)tex->width)  {x = (int)tex->width - 1;}
    if (y >= (int)tex->height) {y = (int)tex->height - 1;}

    const uint8 *src = tex->pixels + ((size_t)y * tex->width + (size_t)x) * 4;
    out_rgba[0] = src[0];
    out_rgba[1] = src[1];
    out_rgba[2] = src[2];
    out_rgba[3] = src[3];
}
