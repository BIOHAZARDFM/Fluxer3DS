#include "gif_player.h"
#include "stb_image.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GIF_FILE_LIMIT (8 * 1024 * 1024)
#define GIF_FRAME_LIMIT 30
#define GIF_PIXEL_LIMIT (400 * 240)

static unsigned gif_next_pow2(unsigned v) {
    if (v < 64) return 64;
    --v; v |= v >> 1; v |= v >> 2; v |= v >> 4; v |= v >> 8; v |= v >> 16;
    return v + 1;
}
static unsigned gif_morton(unsigned x, unsigned y) {
    return (x & 1U) | ((y & 1U) << 1) | ((x & 2U) << 1) |
           ((y & 2U) << 2) | ((x & 4U) << 2) | ((y & 4U) << 3);
}
static bool gif_upload_frame(GifPlayer *p) {
    unsigned tw=gif_next_pow2((unsigned)p->width);
    unsigned th=gif_next_pow2((unsigned)p->height);
    size_t bytes=(size_t)tw*th*4U;
    unsigned char *tiled=(unsigned char *)linearAlloc(bytes);
    unsigned tx,ty;
    const unsigned char *frame;
    if(!tiled) return false;
    memset(tiled,0,bytes);
    frame=p->frames+(size_t)p->frame_index*p->width*p->height*4U;
    for(ty=0;ty<th;ty+=8) for(tx=0;tx<tw;tx+=8) {
        unsigned py,px;
        unsigned tile=(ty/8)*(tw/8)+tx/8;
        for(py=0;py<8;py++) for(px=0;px<8;px++) {
            unsigned x=tx+px,y=ty+py;
            size_t dst=((size_t)tile*64U+gif_morton(px,py))*4U;
            if(x<(unsigned)p->width&&y<(unsigned)p->height) {
                const unsigned char *s=frame+((size_t)y*p->width+x)*4U;
                tiled[dst]=s[3]; tiled[dst+1]=s[2];
                tiled[dst+2]=s[1]; tiled[dst+3]=s[0];
            }
        }
    }
    C3D_TexUpload(&p->texture,tiled);
    linearFree(tiled);
    return true;
}
bool gif_player_open(const char *path,GifPlayer *p) {
    FILE *f=NULL;
    unsigned char *data=NULL;
    long length;
    int frames=0,comp=0;
    unsigned tw,th;
    if(!path||!p) return false;
    memset(p,0,sizeof(*p));
    f=fopen(path,"rb");
    if(!f) return false;
    if(fseek(f,0,SEEK_END)!=0||(length=ftell(f))<=0||
       length>GIF_FILE_LIMIT||fseek(f,0,SEEK_SET)!=0) goto fail;
    data=(unsigned char *)malloc((size_t)length);
    if(!data||fread(data,1,(size_t)length,f)!=(size_t)length) goto fail;
    p->frames=stbi_load_gif_from_memory(data,(int)length,&p->delays,
        &p->width,&p->height,&frames,&comp,4);
    if(!p->frames||p->width<=0||p->height<=0||frames<1||
       frames>GIF_FRAME_LIMIT||
       (size_t)p->width*p->height*frames>GIF_PIXEL_LIMIT*GIF_FRAME_LIMIT||
       p->width>400||p->height>240) goto fail;
    p->frame_count=frames;
    tw=gif_next_pow2((unsigned)p->width);
    th=gif_next_pow2((unsigned)p->height);
    if(!C3D_TexInit(&p->texture,tw,th,GPU_RGBA8)) goto fail;
    p->subtex.width=(u16)p->width;
    p->subtex.height=(u16)p->height;
    p->subtex.left=0.0f; p->subtex.top=1.0f;
    p->subtex.right=(float)p->width/tw;
    p->subtex.bottom=1.0f-(float)p->height/th;
    p->image.tex=&p->texture; p->image.subtex=&p->subtex;
    C3D_TexSetFilter(&p->texture,GPU_LINEAR,GPU_LINEAR);
    p->frame_index=0;
    if(!gif_upload_frame(p)) { C3D_TexDelete(&p->texture); goto fail; }
    p->last_frame_ms=osGetTime();
    p->valid=true;
    fclose(f); free(data);
    return true;
fail:
    if(f) fclose(f);
    free(data);
    if(p->frames) stbi_image_free(p->frames);
    if(p->delays) free(p->delays);
    memset(p,0,sizeof(*p));
    return false;
}
void gif_player_update(GifPlayer *p,u64 now_ms) {
    int delay;
    if(!p||!p->valid||p->frame_count<2) return;
    delay=p->delays?p->delays[p->frame_index]:100;
    if(delay<20) delay=100;
    if(delay>1000) delay=1000;
    if(now_ms-p->last_frame_ms<(u64)delay) return;
    p->frame_index=(p->frame_index+1)%p->frame_count;
    p->last_frame_ms=now_ms;
    gif_upload_frame(p);
}
void gif_player_close(GifPlayer *p) {
    if(!p) return;
    if(p->valid) C3D_TexDelete(&p->texture);
    if(p->frames) stbi_image_free(p->frames);
    if(p->delays) free(p->delays);
    memset(p,0,sizeof(*p));
}
