#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_GIF
#include "stb_image.h"
#include "image_loader.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned next_pow2(unsigned v) {
    if (v < 64) return 64;
    --v; v |= v >> 1; v |= v >> 2; v |= v >> 4; v |= v >> 8; v |= v >> 16;
    return v + 1;
}
static unsigned morton(unsigned x, unsigned y) {
    return (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) |
           ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3);
}
bool image_load_from_file(const char *path, LoadedTexture *out) {
    FILE *f = NULL;
    unsigned char *bytes = NULL, *pixels = NULL, *tiled = NULL;
    long length;
    int w = 0, h = 0, channels = 0;
    unsigned tw, th, tx, ty;
    size_t tiled_size;
    bool ok = false;
    if (!path || !out) return false;
    memset(out, 0, sizeof(*out));
    f = fopen(path, "rb");
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0 || (length = ftell(f)) <= 0 ||
        length > 8 * 1024 * 1024 || fseek(f, 0, SEEK_SET) != 0) goto done;
    bytes = (unsigned char *)malloc((size_t)length);
    if (!bytes || fread(bytes, 1, (size_t)length, f) != (size_t)length) goto done;
    pixels = stbi_load_from_memory(bytes, (int)length, &w, &h, &channels, 4);
    if (!pixels || w <= 0 || h <= 0) goto done;
    if (w > 1024 || h > 1024) goto done;
    tw = next_pow2((unsigned)w); th = next_pow2((unsigned)h);
    tiled_size = (size_t)tw * th * 4;
    tiled = (unsigned char *)linearAlloc(tiled_size);
    if (!tiled) goto done;
    memset(tiled, 0, tiled_size);
    for (ty = 0; ty < th; ty += 8) {
        for (tx = 0; tx < tw; tx += 8) {
            unsigned tile = (ty / 8) * (tw / 8) + tx / 8;
            unsigned py, px;
            for (py = 0; py < 8; ++py) for (px = 0; px < 8; ++px) {
                unsigned sx = tx + px, sy = ty + py;
                unsigned m = morton(px, py);
                size_t dst = ((size_t)tile * 64 + m) * 4;
                if (sx < (unsigned)w && sy < (unsigned)h) {
                    const unsigned char *src = pixels + ((size_t)sy * w + sx) * 4;
                    tiled[dst] = src[3]; tiled[dst+1] = src[2];
                    tiled[dst+2] = src[1]; tiled[dst+3] = src[0];
                }
            }
        }
    }
    if (!C3D_TexInit(&out->tex, tw, th, GPU_RGBA8)) goto done;
    C3D_TexUpload(&out->tex, tiled);
    out->subtex.width = (u16)w; out->subtex.height = (u16)h;
    out->subtex.left = 0.0f; out->subtex.top = 1.0f;
    out->subtex.right = (float)w / tw;
    out->subtex.bottom = 1.0f - (float)h / th;
    out->image.tex = &out->tex; out->image.subtex = &out->subtex;
    out->src_width = w; out->src_height = h; out->valid = true;
    ok = true;
done:
    if (f) fclose(f);
    if (bytes) free(bytes);
    if (pixels) stbi_image_free(pixels);
    if (tiled) linearFree(tiled);
    return ok;
}
void image_texture_free(LoadedTexture *tex) {
    if (tex && tex->valid) { C3D_TexDelete(&tex->tex); memset(tex, 0, sizeof(*tex)); }
}
void image_fit_dims(int sw, int sh, int bw, int bh, float *sx, float *sy, float *ox, float *oy) {
    float s;
    if (sw <= 0 || sh <= 0 || bw <= 0 || bh <= 0) {
        *sx = *sy = 1.0f; *ox = *oy = 0.0f; return;
    }
    s = (float)bw / sw;
    if ((float)bh / sh < s) s = (float)bh / sh;
    *sx = *sy = s;
    *ox = (bw - sw * s) * 0.5f;
    *oy = (bh - sh * s) * 0.5f;
}
