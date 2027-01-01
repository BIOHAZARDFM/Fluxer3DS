#pragma once
#include <3ds.h>
#include <citro2d.h>
#include <stdbool.h>

typedef struct {
    C3D_Tex texture;
    Tex3DS_SubTexture subtex;
    C2D_Image image;
    unsigned char *frames;
    int *delays;
    int width, height, frame_count, frame_index;
    u64 last_frame_ms;
    bool valid;
} GifPlayer;

bool gif_player_open(const char *path, GifPlayer *player);
void gif_player_update(GifPlayer *player, u64 now_ms);
void gif_player_close(GifPlayer *player);
