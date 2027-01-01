#include "camera_preview.h"
#include <stdlib.h>
#include <string.h>
#include <malloc.h>

#define PREVIEW_W 400
#define PREVIEW_H 240
#define PREVIEW_PIXELS (PREVIEW_W * PREVIEW_H)
#define PREVIEW_BYTES (PREVIEW_PIXELS * sizeof(u16))
#define TEX_W 512
#define TEX_H 256

static u16 *s_pixels;
static u8 *s_tiled;
static C3D_Tex s_texture;
static Tex3DS_SubTexture s_subtex;
static C2D_Image s_image;
static Handle s_event;
static u32 s_transfer_bytes;
static bool s_camera_ready;
static bool s_texture_ready;

static unsigned morton8(unsigned x, unsigned y) {
    return (x & 1U) | ((y & 1U) << 1) |
           ((x & 2U) << 1) | ((y & 2U) << 2) |
           ((x & 4U) << 2) | ((y & 4U) << 3);
}

static void upload_preview(void) {
    unsigned tx, ty;
    for (ty = 0; ty < TEX_H; ty += 8) {
        for (tx = 0; tx < TEX_W; tx += 8) {
            unsigned py, px;
            unsigned tile = (ty / 8) * (TEX_W / 8) + tx / 8;
            for (py = 0; py < 8; ++py) {
                for (px = 0; px < 8; ++px) {
                    unsigned x = tx + px, y = ty + py;
                    size_t dst = ((size_t)tile * 64U +
                                  morton8(px, py)) * 4U;
                    if (x < PREVIEW_W && y < PREVIEW_H) {
                        u16 v = s_pixels[y * PREVIEW_W + x];
                        s_tiled[dst] = 255;
                        s_tiled[dst + 1] = (u8)(((v & 31U) * 255U) / 31U);
                        s_tiled[dst + 2] = (u8)((((v >> 5) & 63U) * 255U) / 63U);
                        s_tiled[dst + 3] = (u8)((((v >> 11) & 31U) * 255U) / 31U);
                    } else {
                        memset(s_tiled + dst, 0, 4);
                    }
                }
            }
        }
    }
    C3D_TexUpload(&s_texture, s_tiled);
}

bool camera_preview_start(void) {
    Result rc;
    if (s_camera_ready) return true;

    s_pixels = (u16 *)memalign(0x1000, PREVIEW_BYTES);
    s_tiled = (u8 *)linearAlloc((size_t)TEX_W * TEX_H * 4U);
    if (!s_pixels || !s_tiled) goto fail;

    memset(s_pixels, 0, PREVIEW_BYTES);
    memset(s_tiled, 0, (size_t)TEX_W * TEX_H * 4U);

    if (!C3D_TexInit(&s_texture, TEX_W, TEX_H, GPU_RGBA8)) goto fail;
    s_texture_ready = true;
    s_subtex.width = PREVIEW_W;
    s_subtex.height = PREVIEW_H;
    s_subtex.left = 0.0f;
    s_subtex.top = 1.0f;
    s_subtex.right = (float)PREVIEW_W / (float)TEX_W;
    s_subtex.bottom = 1.0f - (float)PREVIEW_H / (float)TEX_H;
    s_image.tex = &s_texture;
    s_image.subtex = &s_subtex;
    C3D_TexSetFilter(&s_texture, GPU_LINEAR, GPU_LINEAR);

    rc = camInit();
    if (R_FAILED(rc)) goto fail;
    rc = CAMU_SetSize(SELECT_OUT1, SIZE_CTR_TOP_LCD, CONTEXT_A);
    if (R_FAILED(rc)) goto fail_cam;
    rc = CAMU_SetOutputFormat(SELECT_OUT1, OUTPUT_RGB_565, CONTEXT_A);
    if (R_FAILED(rc)) goto fail_cam;
    CAMU_SetNoiseFilter(SELECT_OUT1, true);
    CAMU_SetAutoExposure(SELECT_OUT1, true);
    CAMU_SetAutoWhiteBalance(SELECT_OUT1, true);
    CAMU_SetTrimming(PORT_CAM1, false);
    rc = CAMU_GetMaxBytes(&s_transfer_bytes, PREVIEW_W, PREVIEW_H);
    if (R_FAILED(rc) || !s_transfer_bytes) goto fail_cam;
    rc = CAMU_SetTransferBytes(PORT_CAM1, s_transfer_bytes,
                               PREVIEW_W, PREVIEW_H);
    if (R_FAILED(rc)) goto fail_cam;
    rc = CAMU_Activate(SELECT_OUT1);
    if (R_FAILED(rc)) goto fail_cam;
    rc = CAMU_ClearBuffer(PORT_CAM1);
    if (R_FAILED(rc)) goto fail_active;
    rc = CAMU_StartCapture(PORT_CAM1);
    if (R_FAILED(rc)) goto fail_active;

    s_camera_ready = true;
    return true;

fail_active:
    CAMU_Activate(SELECT_NONE);
fail_cam:
    camExit();
fail:
    camera_preview_stop();
    return false;
}

bool camera_preview_update(void) {
    Result rc;
    if (!s_camera_ready || !s_pixels || !s_tiled) return false;
    if (s_event) {
        svcCloseHandle(s_event);
        s_event = 0;
    }
    rc = CAMU_SetReceiving(&s_event, s_pixels, PORT_CAM1,
                           PREVIEW_BYTES, (s16)s_transfer_bytes);
    if (R_FAILED(rc)) return false;
    rc = svcWaitSynchronization(s_event, 100000000ULL);
    if (R_FAILED(rc)) return false;
    upload_preview();
    return true;
}

void camera_preview_stop(void) {
    if (s_event) {
        svcCloseHandle(s_event);
        s_event = 0;
    }
    if (s_camera_ready) {
        CAMU_StopCapture(PORT_CAM1);
        CAMU_Activate(SELECT_NONE);
        camExit();
        s_camera_ready = false;
    }
    if (s_texture_ready) {
        C3D_TexDelete(&s_texture);
        s_texture_ready = false;
    }
    if (s_tiled) {
        linearFree(s_tiled);
        s_tiled = NULL;
    }
    if (s_pixels) {
        free(s_pixels);
        s_pixels = NULL;
    }
    memset(&s_image, 0, sizeof(s_image));
}

C2D_Image *camera_preview_image(void) {
    return s_texture_ready ? &s_image : NULL;
}
