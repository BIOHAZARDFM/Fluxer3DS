#pragma once
#include <3ds.h>
#include <citro2d.h>
#include <stdbool.h>

bool camera_preview_start(void);
bool camera_preview_update(void);
void camera_preview_stop(void);
C2D_Image *camera_preview_image(void);
