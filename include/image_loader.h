#pragma once
#include <3ds.h>
#include <citro2d.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    C3D_Tex tex;
    Tex3DS_SubTexture subtex;
    C2D_Image image;
    bool valid;
    int src_width;
    int src_height;
} LoadedTexture;

bool image_load_from_file(const char *path, LoadedTexture *out);
void image_texture_free(LoadedTexture *tex);
void image_fit_dims(int src_w, int src_h, int box_w, int box_h,
                    float *scale_x, float *scale_y,
                    float *offset_x, float *offset_y);
