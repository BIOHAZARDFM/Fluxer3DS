
#include <3ds.h>
#include <citro2d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <malloc.h>
#include <sys/stat.h>
#include <dirent.h>
#include <curl/curl.h>
#include <zlib.h>
#include "altcha.h"
#include "cacert_bundle.h"
#include "image_loader.h"
#include "gif_player.h"
#include "camera_preview.h"
#include "voice_message.h"

static u32 theme_color(u8 r, u8 g, u8 b, u8 a);
static int ui_dark_mode = 0;
static u8 theme_primary[3] = {119,202,225};
static u8 theme_secondary[3] = {35,151,190};
static int theme_edit_target = 0;
static int theme_wheel_open = 0;

#define API_BASE       "https://api.fluxer.app/v1"
#define SOC_ALIGN      0x1000
#define SOC_BUFFERSIZE 0x100000
#define HTTP_BODY_MAX  262144
#define MESSAGE_BODY_MAX 262144
#define TOKEN_MAX      2048
#define INPUT_MAX      384

#define COL_BG       theme_color(119, 202, 225, 255)
#define COL_PANEL    theme_color(225, 247, 251, 238)
#define COL_PANEL2   theme_color(176, 226, 239, 255)
#define COL_ACCENT   theme_color(35, 151, 190, 255)
#define COL_TEXT     theme_color(24, 65, 83, 255)
#define COL_MUTED    theme_color(72, 119, 137, 255)
#define COL_GREEN    theme_color(44, 151, 115, 255)
#define COL_RED      theme_color(190, 75, 75, 255)

static u32 *soc_buffer = NULL;
static int network_ready = 0;
static int sslc_ready = 0;

static char session_token[TOKEN_MAX];
static int session_loaded_from_disk = 0;
static char account_name[96] = "Not signed in";
static char status_text[256] =
    "Connect to Wi-Fi, then sign in.";

/* Universal-DB installs the 3DSX by itself. Embed the CA roots in the
   executable and materialize the app's data file on first launch. */
static int install_ca_bundle(void)
{
    const char *path = "sdmc:/3ds/Fluxer3DS/data/ssl/cacert.pem";
    FILE *f;
    long size = 0;

    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/3ds/Fluxer3DS", 0777);
    mkdir("sdmc:/3ds/Fluxer3DS/data", 0777);
    mkdir("sdmc:/3ds/Fluxer3DS/data/ssl", 0777);

    /* Always refresh the on-card copy from the bundle embedded in this
       executable. A previous version may be large enough to look valid but
       still contain expired or incomplete trust roots. */
    f = fopen(path, "wb");
    if (!f)
        return 0;
    if (fwrite(fluxer_ca_bundle, 1, sizeof(fluxer_ca_bundle) - 1, f)
        != sizeof(fluxer_ca_bundle) - 1) {
        fclose(f);
        return 0;
    }
    if (fclose(f) != 0)
        return 0;
    return 1;
}

static char mfa_ticket[256];
static char pending_login_body[INPUT_MAX * 4 + 128];
static char pending_captcha_token[4096];
static char captcha_retry_response[HTTP_BODY_MAX];

static int app_state = 0;
/*
    0 = Login screen
    1 = MFA screen
    2 = Signed in
    3 = Error screen
*/

static C2D_Font ui_font;
static C2D_TextBuf text_buffer;


static u32 theme_color(u8 r, u8 g, u8 b, u8 a)
{
    int rr=r, gg=g, bb=b;
    if(r==119 && g==202 && b==225) { rr=theme_primary[0]; gg=theme_primary[1]; bb=theme_primary[2]; }
    else if(r==35 && g==151 && b==190) { rr=theme_secondary[0]; gg=theme_secondary[1]; bb=theme_secondary[2]; }
    else if (g > r && b > r && b > 100) {
        int brightness=(r*30+g*59+b*11)/100;
        int t=brightness;
        if(t<55)t=55;
        if(t>235)t=235;
        t=(t-55)*255/180;
        rr=(theme_secondary[0]*(255-t)+theme_primary[0]*t)/255;
        gg=(theme_secondary[1]*(255-t)+theme_primary[1]*t)/255;
        bb=(theme_secondary[2]*(255-t)+theme_primary[2]*t)/255;
    }
    if (ui_dark_mode) {
        int luminance=(rr*30+gg*59+bb*11)/100;
        if(luminance>=190) rr=gg=bb=58;
        else if(luminance>=105) rr=gg=bb=82;
        else rr=gg=bb=222;
    } else if(r>180&&g>180&&b>180) {
        rr=gg=bb=250;
    }
    return C2D_Color32((u8)rr,(u8)gg,(u8)bb,a);
}

static void save_ui_theme(void)
{
    FILE *f;
    mkdir("sdmc:/3ds",0777);
    mkdir("sdmc:/3ds/Fluxer3DS",0777);
    f=fopen("sdmc:/3ds/Fluxer3DS/theme.dat","wb");
    if(!f)return;
    fwrite(theme_primary,1,3,f);
    fwrite(theme_secondary,1,3,f);
    fclose(f);
}
static void load_ui_theme(void)
{
    FILE *f=fopen("sdmc:/3ds/Fluxer3DS/theme.dat","rb");
    u8 colors[6];
    if(!f)return;
    if(fread(colors,1,6,f)==6) {
        memcpy(theme_primary,colors,3);
        memcpy(theme_secondary,colors+3,3);
    }
    fclose(f);
}
static void hsv_to_rgb(float h,float s,u8 *r,u8 *g,u8 *b)
{
    float c=s, x=c*(1.0f-fabsf(fmodf(h/60.0f,2.0f)-1.0f));
    float rr=0,gg=0,bb=0;
    if(h<60){rr=c;gg=x;} else if(h<120){rr=x;gg=c;}
    else if(h<180){gg=c;bb=x;} else if(h<240){gg=x;bb=c;}
    else if(h<300){rr=x;bb=c;} else {rr=c;bb=x;}
    *r=(u8)(rr*255.0f); *g=(u8)(gg*255.0f); *b=(u8)(bb*255.0f);
}
static void draw_theme_color_wheel(void)
{
    int ring,step;
    const float cx=96.0f,cy=174.0f;
    for(ring=1;ring<=8;ring++) {
        float sat=(float)ring/8.0f;
        float radius=7.0f+(float)ring*7.0f;
        for(step=0;step<72;step++) {
            float angle=(float)step*5.0f;
            float rad=angle*0.0174532925f;
            u8 r,g,b;
            hsv_to_rgb(angle,sat,&r,&g,&b);
            C2D_DrawCircleSolid(cx+cosf(rad)*radius,cy+sinf(rad)*radius,0.0f,4.2f,C2D_Color32(r,g,b,255));
        }
    }
}
static void choose_theme_color(int x,int y)
{
    float dx=(float)x-96.0f,dy=(float)y-174.0f;
    float radius=sqrtf(dx*dx+dy*dy);
    float angle=atan2f(dy,dx)*57.2957795f;
    u8 *target=theme_edit_target?theme_secondary:theme_primary;
    if(angle<0)angle+=360.0f;
    if(radius>64.0f)radius=64.0f;
    hsv_to_rgb(angle,radius/64.0f,&target[0],&target[1],&target[2]);
    save_ui_theme();
}


/* ---------------------------------------------------------
   GENERAL HELPERS
   --------------------------------------------------------- */

static void set_error(char *detail, size_t size,
                      const char *stage, Result rc)
{
    if (detail && size > 0) {
        snprintf(detail, size, "%s: 0x%08lX",
                 stage, (unsigned long)rc);
    }
}

static int hex_digit_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static unsigned int read_json_u16(const char *p)
{
    unsigned int value = 0;
    int i;
    for (i = 0; i < 4; i++) {
        int h = hex_digit_value(p[i]);
        if (h < 0) return 0xFFFFFFFFu;
        value = (value << 4) | (unsigned int)h;
    }
    return value;
}

static void append_utf8_codepoint(char *out, size_t cap, size_t *used,
                                  unsigned int cp)
{
    unsigned char bytes[4];
    size_t count, i;
    if (cp <= 0x7F) { bytes[0] = (unsigned char)cp; count = 1; }
    else if (cp <= 0x7FF) {
        bytes[0] = (unsigned char)(0xC0 | (cp >> 6));
        bytes[1] = (unsigned char)(0x80 | (cp & 0x3F)); count = 2;
    } else if (cp <= 0xFFFF) {
        bytes[0] = (unsigned char)(0xE0 | (cp >> 12));
        bytes[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        bytes[2] = (unsigned char)(0x80 | (cp & 0x3F)); count = 3;
    } else if (cp <= 0x10FFFF) {
        bytes[0] = (unsigned char)(0xF0 | (cp >> 18));
        bytes[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
        bytes[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        bytes[3] = (unsigned char)(0x80 | (cp & 0x3F)); count = 4;
    } else return;
    if (*used + count >= cap) return;
    for (i = 0; i < count; i++) out[(*used)++] = (char)bytes[i];
}


static int json_string(const char *json,const char *key,char *out,size_t out_size);
/* Read only direct members of a JSON object. The older strstr-based helper
   could accidentally pick "content"/"id" from nested embeds or attachments. */
static const char *json_value_end(const char *p) {
    int depth=0, quoted=0, escaped=0;
    if(!p) return NULL;
    while(*p==' '||*p=='\t'||*p=='\r'||*p=='\n') p++;
    if(*p=='"') {
        p++;
        while(*p) {
            if(escaped) escaped=0;
            else if(*p=='\\') escaped=1;
            else if(*p=='"') return p+1;
            p++;
        }
        return NULL;
    }
    if(*p=='{'||*p=='[') {
        char open=*p, close=(open=='{'?'}':']');
        depth=1; p++;
        while(*p&&depth) {
            if(quoted) {
                if(escaped) escaped=0;
                else if(*p=='\\') escaped=1;
                else if(*p=='"') quoted=0;
            } else {
                if(*p=='"') quoted=1;
                else if(*p==open) depth++;
                else if(*p==close) depth--;
            }
            p++;
        }
        return depth==0?p:NULL;
    }
    while(*p&&*p!=','&&*p!='}'&&*p!=']') p++;
    return p;
}
static int json_member_span(const char *obj,const char *key,
                            const char **value_start,const char **value_end) {
    const char *p=obj;
    size_t key_len;
    if(!p||!key||*p!='{') return 0;
    key_len=strlen(key); p++;
    for(;;) {
        const char *ks,*ke,*vs,*ve;
        while(*p==' '||*p=='\t'||*p=='\r'||*p=='\n'||*p==',') p++;
        if(*p=='}'||!*p) return 0;
        if(*p!='"') return 0;
        ks=++p;
        while(*p&&(*p!='"'||(p>ks&&p[-1]=='\\'))) p++;
        if(!*p) return 0;
        ke=p++;
        while(*p==' '||*p=='\t'||*p=='\r'||*p=='\n') p++;
        if(*p++!=':') return 0;
        while(*p==' '||*p=='\t'||*p=='\r'||*p=='\n') p++;
        vs=p; ve=json_value_end(vs); if(!ve) return 0;
        if((size_t)(ke-ks)==key_len&&memcmp(ks,key,key_len)==0) {
            if(value_start) *value_start=vs;
            if(value_end) *value_end=ve;
            return 1;
        }
        p=ve;
        while(*p==' '||*p=='\t'||*p=='\r'||*p=='\n') p++;
        if(*p=='}'||!*p) return 0;
        if(*p!=',') return 0;
        p++;
    }
}
static int json_top_string(const char *obj,const char *key,char *out,size_t cap) {
    const char *vs,*ve;
    char wrapped[4096];
    size_t n;
    if(!json_member_span(obj,key,&vs,&ve)||*vs!='"') { if(cap) out[0]='\0'; return 0; }
    n=(size_t)(ve-vs);
    if(n+8>=sizeof(wrapped)) { if(cap) out[0]='\0'; return 0; }
    memcpy(wrapped,"{\"v\":",5); memcpy(wrapped+5,vs,n);
    wrapped[5+n]='}'; wrapped[6+n]='\0';
    return json_string(wrapped,"v",out,cap);
}
static int json_top_object(const char *obj,const char *key,char *out,size_t cap) {
    const char *vs,*ve; size_t n;
    if(!json_member_span(obj,key,&vs,&ve)||*vs!='{') { if(cap) out[0]='\0'; return 0; }
    n=(size_t)(ve-vs); if(n>=cap) { if(cap) out[0]='\0'; return 0; }
    memcpy(out,vs,n); out[n]='\0'; return 1;
}

static int json_string(const char *json, const char *key,
                       char *out, size_t out_size)
{
    char needle[80];
    const char *p;
    size_t n = 0;
    int truncated = 0;

    if (!json || !key || !out || out_size < 2) return 0;
    out[0] = '\0';
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    p = strstr(json, needle);
    if (!p) return 0;
    p = strchr(p + strlen(needle), ':');
    if (!p) return 0;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '"') return 0;
    p++;

    while (*p && *p != '"') {
        unsigned int cp;
        if (*p == '\\') {
            p++;
            if (!*p) break;
            if (*p == 'u') {
                unsigned int first;
                p++;
                if (strlen(p) < 4 || (first = read_json_u16(p)) == 0xFFFFFFFFu) {
                    /* Ignore malformed/unsupported escape sequences. */
                    p += strlen(p);
                    break;
                }
                p += 4;
                cp = first;
                if (first >= 0xD800 && first <= 0xDBFF &&
                    p[0] == '\\' && p[1] == 'u' && strlen(p + 2) >= 4) {
                    unsigned int second = read_json_u16(p + 2);
                    if (second >= 0xDC00 && second <= 0xDFFF) {
                        cp = 0x10000 + ((first - 0xD800) << 10) + (second - 0xDC00);
                        p += 6;
                    } else cp = '?';
                } else if (first >= 0xD800 && first <= 0xDFFF) {
                    /* Unsupported surrogate: omit it rather than showing '?'. */
                    continue;
                }
                if (!truncated) {
                    size_t before = n;
                    append_utf8_codepoint(out, out_size, &n, cp);
                    if (n == before) truncated = 1;
                }
                continue;
            }
            switch (*p) {
                case '"': cp = '"'; break;
                case '\\': cp = '\\'; break;
                case '/': cp = '/'; break;
                case 'b': cp = '\b'; break;
                case 'f': cp = '\f'; break;
                case 'n': cp = '\n'; break;
                case 'r': cp = '\r'; break;
                case 't': cp = '\t'; break;
                default: cp = (unsigned char)*p; break;
            }
            p++;
        } else {
            cp = (unsigned char)*p++;
        }
        if (!truncated) {
            size_t before = n;
            append_utf8_codepoint(out, out_size, &n, cp);
            if (n == before) truncated = 1;
        }
    }
    out[n] = '\0';
    return (*p == '"');
}

static int json_escape(const char *input,
                       char *output, size_t output_size)
{
    size_t n = 0;

    if (!input || !output || output_size < 3)
        return 0;

    while (*input) {
        unsigned char c = (unsigned char)*input++;

        if (c == '"' || c == '\\') {
            if (n + 2 >= output_size)
                return 0;

            output[n++] = '\\';
            output[n++] = (char)c;
        }
        else if (c < 32) {
            if (n + 1 >= output_size)
                return 0;

            output[n++] = ' ';
        }
        else {
            if (n + 1 >= output_size)
                return 0;

            output[n++] = (char)c;
        }
    }

    output[n] = '\0';
    return 1;
}


static Result api_request(HTTPC_RequestMethod method,const char *path,const char *body,const char *auth_token,const char *captcha_token,char *response,size_t response_size,u32 *http_status,char *detail,size_t detail_size);
static int keyboard_input(const char *hint,char *output,size_t output_size,int password_mode);
static void load_home_data(void);
static int save_session_token(void);
static int load_session_token(void);
static void delete_saved_session(void);

/* ---------------- Fluxer chat browser ---------------- */
#define MAX_ITEMS 256
#define MAX_MESSAGES 50
typedef struct { char id[32]; char name[72]; char peer_id[32]; int type; } ChatItem;
#define MAX_MESSAGE_ATTACHMENTS 4
typedef struct {
    char url[512];
    char name[96];
    char mime[96];
    int is_image;
    int is_video;
    int is_audio;
} ChatAttachment;
typedef struct {
    char id[32];
    char author[48];
    char content[512];
    ChatAttachment attachments[MAX_MESSAGE_ATTACHMENTS];
    int attachment_count;
    char embed_title[96];
    char embed_description[160];
    char embed_url[256];
    char embed_provider[72];
} ChatMessage;
typedef struct { char id[32]; char name[40]; int animated; } GuildExpression;
typedef struct { char id[32]; char name[72]; int dm_index; } FriendItem;
static ChatItem dm_items[MAX_ITEMS], guild_items[MAX_ITEMS], channel_items[MAX_ITEMS];
static FriendItem friend_items[MAX_ITEMS];
static ChatMessage message_items[MAX_MESSAGES];
#define MAX_EXPRESSIONS 32
static GuildExpression guild_emojis[MAX_EXPRESSIONS],guild_stickers[MAX_EXPRESSIONS];
static int guild_emoji_count=0,guild_sticker_count=0;
static char expressions_guild_id[32]="";
static int dm_count=0,guild_count=0,channel_count=0,message_count=0,friend_count=0;
static int circle_scroll_latch=0;
static int chat_cursor_enabled=0;
static LoadedTexture media_texture;
static GifPlayer media_gif;
static int media_viewer_open=0;
static char media_viewer_name[96];
static float chat_cursor_x=200.0f,chat_cursor_y=120.0f;
static u64 chat_cursor_last_move=0;
static int screen_state=0,selected_index=0,list_offset=0,active_guild=0,active_channel=0,active_is_dm=0;
static int chat_return_screen=0,chat_return_selection=0;
static int settings_return_screen=0;
static int transition_active=0,pending_guild_index=-1;
static u64 transition_started=0;
static int emoji_panel_open=0,picker_mode=0,picker_selection=0;
static int login_unzip_active=0;
static u64 login_unzip_started=0;
#define ATTACH_MAX_FILES 48
#define ATTACH_FILE_LIMIT 24999999LL
#define CAMERA_WIDTH 400
#define CAMERA_HEIGHT 240
#define CAMERA_RGB_BYTES (CAMERA_WIDTH*CAMERA_HEIGHT*2)
typedef struct { char name[128]; int is_dir; } AttachmentEntry;
static AttachmentEntry attachment_entries[ATTACH_MAX_FILES];
static int attachment_count=0,attachment_selection=0,attachment_offset=0;
static int attachment_browser=0;
static u64 attachment_last_move=0;
static char attachment_dir[256]="sdmc:/";
static char captured_photo_path[256]="sdmc:/3ds/Fluxer3DS/photos/fluxer-photo.png";
static char message_draft[INPUT_MAX]="";
static char home_status[160]="Loading Fluxer chats...",selected_channel_name[72]="";

static const char *object_end(const char *p) {
    int depth=0, quoted=0, escaped=0;
    for(;*p;p++) {
        if(quoted) { if(escaped) escaped=0; else if(*p=='\\') escaped=1; else if(*p=='"') quoted=0; }
        else { if(*p=='"') quoted=1; else if(*p=='{') depth++; else if(*p=='}') { depth--; if(depth==0) return p+1; } }
    }
    return NULL;
}
static int json_int_value(const char *json,const char *key,int fallback) {
    char needle[80]; const char *p;
    snprintf(needle,sizeof(needle),"\"%s\"",key);
    p=strstr(json,needle); if(!p) return fallback;
    p=strchr(p+strlen(needle),':'); return p?atoi(p+1):fallback;
}
static int parse_items(const char *json,ChatItem *out,int max,int dm) {
    const char *p=strchr(json,'['); int count=0;
    if (!p)
        return 0;
    p++;
    while(*p && count<max) {
        if(*p=='{') {
            const char *end=object_end(p); char obj[8192]; size_t n;
            if (!end)
                break;
            n = (size_t)(end - p);
            if (n >= sizeof(obj))
                n = sizeof(obj) - 1;
            memcpy(obj,p,n); obj[n]='\0'; memset(&out[count],0,sizeof(out[count]));
            json_string(obj,"id",out[count].id,sizeof(out[count].id));
            json_string(obj,"name",out[count].name,sizeof(out[count].name));
            out[count].type=json_int_value(obj,"type",0);
            if(dm) {
                const char *r=strstr(obj,"\"recipients\"");
                char display_name[72]={0};
                if(r) {
                    const char *person=strchr(r,'{');
                    const char *person_end=person?object_end(person):NULL;
                    if(person&&person_end) {
                        char person_obj[1024]; size_t pn=(size_t)(person_end-person);
                        if(pn>=sizeof(person_obj)) pn=sizeof(person_obj)-1;
                        memcpy(person_obj,person,pn); person_obj[pn]='\0';
                        json_string(person_obj,"id",out[count].peer_id,sizeof(out[count].peer_id));
                        if(!json_string(person_obj,"global_name",display_name,sizeof(display_name)))
                            json_string(person_obj,"username",display_name,sizeof(display_name));
                    }
                }
                if(display_name[0]) snprintf(out[count].name,sizeof(out[count].name),"%s",display_name);
                if(!out[count].name[0]) snprintf(out[count].name,sizeof(out[count].name),"Direct message");
            }
            if(out[count].id[0]) count++;
            p=end;
        } else p++;
    }
    return count;
}
static void load_friends(void) {
    static char response[HTTP_BODY_MAX];
    char detail[128]; u32 code=0; const char *p;
    friend_count=0;
    Result rc=api_request(HTTPC_METHOD_GET,"/users/@me/relationships",NULL,session_token,NULL,response,sizeof(response),&code,detail,sizeof(detail));
    if(R_FAILED(rc)||code!=200) return;
    p=strchr(response,'['); if(!p) return; p++;
    while(*p&&friend_count<MAX_ITEMS) {
        if(*p=='{') {
            const char *end=object_end(p); char obj[4096]; size_t n;
            if(!end) break;
            n=(size_t)(end-p); if(n>=sizeof(obj)) n=sizeof(obj)-1;
            memcpy(obj,p,n); obj[n]='\0';
            if(json_int_value(obj,"type",0)==1) {
                const char *u=strstr(obj,"\"user\""); const char *ue=u?strchr(u,'{'):NULL; const char *uend=ue?object_end(ue):NULL;
                FriendItem *fr=&friend_items[friend_count]; memset(fr,0,sizeof(*fr)); fr->dm_index=-1;
                if(ue&&uend) {
                    char user_obj[1536]; size_t un=(size_t)(uend-ue);
                    if(un>=sizeof(user_obj)) un=sizeof(user_obj)-1;
                    memcpy(user_obj,ue,un); user_obj[un]='\0';
                    /* Match DMs with the nested user ID, not the relationship ID. */
                    json_string(user_obj,"id",fr->id,sizeof(fr->id));
                    if(!json_string(user_obj,"global_name",fr->name,sizeof(fr->name)))
                        json_string(user_obj,"username",fr->name,sizeof(fr->name));
                }
                if(fr->id[0]) {
                    int j; for(j=0;j<dm_count;j++) if(strcmp(dm_items[j].peer_id,fr->id)==0) { fr->dm_index=j; break; }
                    if(!fr->name[0]) snprintf(fr->name,sizeof(fr->name),"Friend");
                    friend_count++;
                }
            }
            p=end;
        } else p++;
    }
}
static void load_home_data(void) {
    static char response[HTTP_BODY_MAX]; char detail[128]; u32 code=0;
    Result rc=api_request(HTTPC_METHOD_GET,"/users/@me/channels",NULL,session_token,NULL,response,sizeof(response),&code,detail,sizeof(detail));
    if(R_FAILED(rc)||code!=200) { snprintf(home_status,sizeof(home_status),"DM list failed: HTTP %lu",(unsigned long)code); return; }
    dm_count=parse_items(response,dm_items,MAX_ITEMS,1);
    rc=api_request(HTTPC_METHOD_GET,"/users/@me/guilds",NULL,session_token,NULL,response,sizeof(response),&code,detail,sizeof(detail));
    if(R_FAILED(rc)||code!=200) { snprintf(home_status,sizeof(home_status),"Loaded DMs; servers failed: HTTP %lu",(unsigned long)code); return; }
    guild_count=parse_items(response,guild_items,MAX_ITEMS,0);
    load_friends();
    snprintf(home_status,sizeof(home_status),"%d friends and %d communities loaded",friend_count,guild_count);
    screen_state=0; selected_index=0; list_offset=0;
}
static void load_guild_channels(int index) {
    static char response[HTTP_BODY_MAX]; char path[128],detail[128]; u32 code=0; int i,n=0;
    if(index<0||index>=guild_count) return;
    snprintf(path,sizeof(path),"/guilds/%s/channels",guild_items[index].id);
    Result rc=api_request(HTTPC_METHOD_GET,path,NULL,session_token,NULL,response,sizeof(response),&code,detail,sizeof(detail));
    if(R_FAILED(rc)||code!=200) {
        snprintf(home_status,sizeof(home_status),"Channels failed: HTTP %lu %.70s",(unsigned long)code,detail);
        return;
    }
    channel_count=parse_items(response,channel_items,MAX_ITEMS,0);
    {
        int raw_count=channel_count;
        for(i=0;i<raw_count;i++) {
            int type=channel_items[i].type;
            /* Keep categories, text, voice, announcement, forum and media entries visible. */
            if(type==0||type==2||type==4||type==5||type==15||type==16)
                channel_items[n++]=channel_items[i];
        }
        channel_count=n;
        active_guild=index;
        screen_state=1;
        selected_index=0;
        list_offset=0;
        if(channel_count==0)
            snprintf(home_status,sizeof(home_status),"No supported channels (API returned %d)",raw_count);
        else
            snprintf(home_status,sizeof(home_status),"%d channels and categories",channel_count);
    }
}
/* Sort decimal snowflake IDs oldest first so chat reads top-to-bottom. */
static void sort_messages_oldest_first(void) {
    int i,j;
    for(i=1;i<message_count;i++) {
        ChatMessage item=message_items[i];
        j=i-1;
        while(j>=0 && item.id[0] && message_items[j].id[0] &&
              (strlen(message_items[j].id)<strlen(item.id) ||
               (strlen(message_items[j].id)==strlen(item.id) &&
                strcmp(message_items[j].id,item.id)>0))) {
            message_items[j+1]=message_items[j];
            j--;
        }
        message_items[j+1]=item;
    }
}

static void append_emoticon(const char *value);
static int parse_expression_array(const char *json,GuildExpression *out,int max) {
    const char *p=strchr(json,'[');
    int count=0;
    if(!p) return 0;
    p++;
    while(*p&&count<max) {
        if(*p=='{') {
            const char *end=object_end(p);
            char obj[2048];
            size_t n;
            if(!end) break;
            n=(size_t)(end-p);
            if(n<sizeof(obj)) {
                memcpy(obj,p,n); obj[n]='\0';
                memset(&out[count],0,sizeof(out[count]));
                json_top_string(obj,"id",out[count].id,sizeof(out[count].id));
                json_top_string(obj,"name",out[count].name,sizeof(out[count].name));
                {
                    const char *a=strstr(obj,"\"animated\"");
                    if(a) { a=strchr(a,':'); if(a) { a++; while(*a==' ')a++; out[count].animated=(*a=='t'); } }
                }
                if(out[count].id[0]&&out[count].name[0]) count++;
            }
            p=end;
        } else p++;
    }
    return count;
}
static void load_guild_expressions(void) {
    static char response[MESSAGE_BODY_MAX];
    char path[128],detail[128],guild_id[32];
    u32 code=0;
    Result rc;
    if(active_guild<0||active_guild>=guild_count) return;
    snprintf(guild_id,sizeof(guild_id),"%s",guild_items[active_guild].id);
    if(!guild_id[0]||strcmp(expressions_guild_id,guild_id)==0) return;
    guild_emoji_count=0; guild_sticker_count=0;
    snprintf(path,sizeof(path),"/guilds/%s/emojis",guild_id);
    rc=api_request(HTTPC_METHOD_GET,path,NULL,session_token,NULL,response,sizeof(response),&code,detail,sizeof(detail));
    if(R_SUCCEEDED(rc)&&code==200)
        guild_emoji_count=parse_expression_array(response,guild_emojis,MAX_EXPRESSIONS);
    code=0; response[0]='\0'; detail[0]='\0';
    snprintf(path,sizeof(path),"/guilds/%s/stickers",guild_id);
    rc=api_request(HTTPC_METHOD_GET,path,NULL,session_token,NULL,response,sizeof(response),&code,detail,sizeof(detail));
    if(R_SUCCEEDED(rc)&&code==200)
        guild_sticker_count=parse_expression_array(response,guild_stickers,MAX_EXPRESSIONS);
    snprintf(expressions_guild_id,sizeof(expressions_guild_id),"%s",guild_id);
}
static int picker_item_count(void) {
    if(picker_mode==1) return guild_emoji_count;
    if(picker_mode==2) return guild_sticker_count;
    return 8;
}
static void send_sticker_message(int index) {
    static char body[128],path[128],detail[128],response[8192],channel_id[32];
    u32 code=0;
    Result rc;
    int item_count=active_is_dm?dm_count:channel_count;
    GuildExpression *sticker;
    if(index<0||index>=guild_sticker_count) return;
    if(active_channel<0||active_channel>=item_count) return;
    sticker=&guild_stickers[index];
    if(!sticker->id[0]) return;
    snprintf(channel_id,sizeof(channel_id),"%s",(active_is_dm?dm_items[active_channel]:channel_items[active_channel]).id);
    snprintf(path,sizeof(path),"/channels/%s/messages",channel_id);
    snprintf(body,sizeof(body),"{\"sticker_ids\":[\"%s\"]}",sticker->id);
    response[0]='\0'; detail[0]='\0';
    rc=api_request(HTTPC_METHOD_POST,path,body,session_token,NULL,response,sizeof(response),&code,detail,sizeof(detail));
    if(R_FAILED(rc)||(code!=200&&code!=201)) {
        snprintf(home_status,sizeof(home_status),"Sticker send failed: HTTP %lu",(unsigned long)code);
        return;
    }
    if(message_count>=MAX_MESSAGES) {
        memmove(&message_items[0],&message_items[1],sizeof(ChatMessage)*(MAX_MESSAGES-1));
        message_count=MAX_MESSAGES-1;
    }
    {
        ChatMessage sent;
        memset(&sent,0,sizeof(sent));
        json_string(response,"id",sent.id,sizeof(sent.id));
        snprintf(sent.author,sizeof(sent.author),"%s",account_name[0]?account_name:"You");
        snprintf(sent.content,sizeof(sent.content),"[Sticker: %.60s]",sticker->name);
        message_items[message_count++]=sent;
        sort_messages_oldest_first();
    }
    list_offset=0;
    snprintf(home_status,sizeof(home_status),"Sticker sent: %.60s",sticker->name);
    emoji_panel_open=0;
}
static void activate_picker_item(int index) {
    static const char *faces[]={":)",":(",":D",";)","<3",":P","xD",":O"};
    char token[96];
    if(picker_mode==2) { send_sticker_message(index); return; }
    if(picker_mode==1) {
        GuildExpression *emoji;
        if(index<0||index>=guild_emoji_count) return;
        emoji=&guild_emojis[index];
        if(emoji->animated) snprintf(token,sizeof(token),"<a:%s:%s>",emoji->name,emoji->id);
        else snprintf(token,sizeof(token),"<:%s:%s>",emoji->name,emoji->id);
        append_emoticon(token);
    } else if(index>=0&&index<8) append_emoticon(faces[index]);
}

static void load_messages(const char *channel_id,const char *name,int is_dm,int index) {
    static char response[MESSAGE_BODY_MAX]; char path[128],detail[128]; u32 code=0; const char *p;
    snprintf(path,sizeof(path),"/channels/%s/messages?limit=50",channel_id);
    Result rc=api_request(HTTPC_METHOD_GET,path,NULL,session_token,NULL,response,sizeof(response),&code,detail,sizeof(detail));
    if(R_FAILED(rc)||code!=200) { snprintf(home_status,sizeof(home_status),"Messages failed: HTTP %lu %.90s",(unsigned long)code,detail); return; }
    message_count=0; p=strchr(response,'['); if(p) p++;
    if(!is_dm) load_guild_expressions();
    while(p&&*p&&message_count<MAX_MESSAGES) {
        if(*p=='{') {
            const char *end=object_end(p); char obj[4096]; size_t n;
            if (!end)
                break;
            n = (size_t)(end - p);
            if (n >= sizeof(obj)) { p=end; continue; }
            memcpy(obj,p,n); obj[n]='\0';
            memset(&message_items[message_count],0,sizeof(ChatMessage));
            json_top_string(obj,"id",message_items[message_count].id,sizeof(message_items[message_count].id));
            json_top_string(obj,"content",message_items[message_count].content,sizeof(message_items[message_count].content));
            {
                char author_obj[1536];
                if(json_top_object(obj,"author",author_obj,sizeof(author_obj))) {
                    if(!json_top_string(author_obj,"global_name",message_items[message_count].author,sizeof(message_items[message_count].author)))
                        json_top_string(author_obj,"username",message_items[message_count].author,sizeof(message_items[message_count].author));
                }
            }
            /* Preserve several attachment entries; media cards map directly
               to this array so each item can be opened independently. */
            {
                const char *av=NULL,*ae=NULL;
                if(json_member_span(obj,"attachments",&av,&ae) && *av=='[') {
                    const char *ap=av+1;
                    while(ap<ae && message_items[message_count].attachment_count<MAX_MESSAGE_ATTACHMENTS) {
                        while(ap<ae && (*ap==' '||*ap=='\t'||*ap=='\r'||*ap=='\n'||*ap==','))ap++;
                        if(ap>=ae||*ap!= '{')break;
                        const char *aend=object_end(ap);
                        if(!aend||aend>ae)break;
                        size_t an=(size_t)(aend-ap);
                        if(an<2048) {
                            char attachment_obj[2048];
                            int ai=message_items[message_count].attachment_count;
                            ChatAttachment *att=&message_items[message_count].attachments[ai];
                            memset(att,0,sizeof(*att));
                            memcpy(attachment_obj,ap,an);attachment_obj[an]='\0';
                            json_top_string(attachment_obj,"url",att->url,sizeof(att->url));
                            json_top_string(attachment_obj,"filename",att->name,sizeof(att->name));
                            json_top_string(attachment_obj,"content_type",att->mime,sizeof(att->mime));
                            att->is_image=(strncmp(att->mime,"image/",6)==0);
                            att->is_video=(strncmp(att->mime,"video/",6)==0);
                            att->is_audio=(strncmp(att->mime,"audio/",6)==0);
                            {
                                const char *ext=strrchr(att->name,'.');
                                if(ext&&(!strcasecmp(ext,".jpg")||!strcasecmp(ext,".jpeg")||
                                   !strcasecmp(ext,".png")||!strcasecmp(ext,".gif")||
                                   !strcasecmp(ext,".webp")))att->is_image=1;
                                if(ext&&(!strcasecmp(ext,".mp4")||!strcasecmp(ext,".m4v")||
                                   !strcasecmp(ext,".mov")||!strcasecmp(ext,".webm")||
                                   !strcasecmp(ext,".ogv")||!strcasecmp(ext,".avi")||
                                   !strcasecmp(ext,".mkv")))att->is_video=1;
                                if(ext&&(!strcasecmp(ext,".mp3")||!strcasecmp(ext,".flac")||
                                   !strcasecmp(ext,".wav")||!strcasecmp(ext,".ogg")||
                                   !strcasecmp(ext,".opus")||!strcasecmp(ext,".m4a")||
                                   !strcasecmp(ext,".aac")))att->is_audio=1;
                            }
                            if(att->url[0])message_items[message_count].attachment_count++;
                        }
                        ap=aend;
                    }
                }
            }
            /* Keep the first rich embed's common display fields. */
            {
                const char *ev=NULL,*ee=NULL;
                if(json_member_span(obj,"embeds",&ev,&ee) && *ev=='[') {
                    const char *ep=ev+1;
                    while(ep<ee && (*ep==' '||*ep=='\\t'||*ep=='\\r'||*ep=='\\n')) ep++;
                    if(ep<ee && *ep=='{') {
                        const char *eend=object_end(ep);
                        if(eend && eend<=ee) {
                            size_t en=(size_t)(eend-ep);
                            char embed_obj[2048];
                            if(en<sizeof(embed_obj)) {
                                memcpy(embed_obj,ep,en); embed_obj[en]='\\0';
                                json_top_string(embed_obj,"title",message_items[message_count].embed_title,sizeof(message_items[message_count].embed_title));
                                json_top_string(embed_obj,"description",message_items[message_count].embed_description,sizeof(message_items[message_count].embed_description));
                                json_top_string(embed_obj,"url",message_items[message_count].embed_url,sizeof(message_items[message_count].embed_url));
                                {
                                    char provider_obj[512];
                                    if(json_top_object(embed_obj,"provider",provider_obj,sizeof(provider_obj)))
                                        json_top_string(provider_obj,"name",message_items[message_count].embed_provider,sizeof(message_items[message_count].embed_provider));
                                }
                            }
                        }
                    }
                }
            }
            if(!message_items[message_count].id[0]) { p=end; continue; }
            if(!message_items[message_count].author[0]) snprintf(message_items[message_count].author,sizeof(message_items[message_count].author),"User");
            message_count++; p=end;
        } else p++;
    }
    sort_messages_oldest_first();
    chat_return_screen=screen_state; chat_return_selection=selected_index;
    active_channel=index; active_is_dm=is_dm; screen_state=2; selected_index=0; list_offset=message_count>3?message_count-3:0; emoji_panel_open=0;
    snprintf(selected_channel_name,sizeof(selected_channel_name),"%s",name);
    snprintf(home_status,sizeof(home_status),"%d recent messages",message_count);
}
static void open_message_keyboard(void) {
    char typed[INPUT_MAX];
    if(!keyboard_input("Write a message",typed,sizeof(typed),0)) return;
    snprintf(message_draft,sizeof(message_draft),"%s",typed);
    memset(typed,0,sizeof(typed));
}
static void append_emoticon(const char *value) {
    size_t used=strlen(message_draft), add=strlen(value);
    if(used+add+1<sizeof(message_draft)) memcpy(message_draft+used,value,add+1);
}

static void refresh_attachment_entries(void) {
    DIR *dir=opendir(attachment_dir);
    struct dirent *entry;
    attachment_count=attachment_selection=attachment_offset=0;
    if(!dir){snprintf(home_status,sizeof(home_status),"Cannot open SD folder.");return;}
    while((entry=readdir(dir))!=NULL&&attachment_count<ATTACH_MAX_FILES){
        char full[512]; struct stat st; AttachmentEntry *out;
        if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,".."))continue;
        snprintf(full,sizeof(full),"%s%s%s",attachment_dir,
            attachment_dir[strlen(attachment_dir)-1]=='/'?"":"/",entry->d_name);
        if(stat(full,&st)!=0)continue;
        out=&attachment_entries[attachment_count++];
        snprintf(out->name,sizeof(out->name),"%s",entry->d_name);
        out->is_dir=S_ISDIR(st.st_mode)?1:0;
    }
    closedir(dir);
}
static int png_chunk(FILE *f,const char type[4],const unsigned char *data,u32 len){
    unsigned char n[4],out[4];uLong crc;
    n[0]=len>>24;n[1]=len>>16;n[2]=len>>8;n[3]=len;
    if(fwrite(n,1,4,f)!=4||fwrite(type,1,4,f)!=4)return 0;
    if(len&&fwrite(data,1,len,f)!=len)return 0;
    crc=crc32(0L,Z_NULL,0);crc=crc32(crc,(const Bytef*)type,4);
    if(len)crc=crc32(crc,(const Bytef*)data,len);
    out[0]=crc>>24;out[1]=crc>>16;out[2]=crc>>8;out[3]=crc;
    return fwrite(out,1,4,f)==4;
}
static int save_camera_png(const u16 *pixels,const char *path){
    const u32 row=1+CAMERA_WIDTH*3,rawlen=row*CAMERA_HEIGHT;
    unsigned char *raw=malloc(rawlen),*packed=NULL;uLongf packedlen;
    FILE *f=NULL;int x,y,ok=0;
    if(!raw)return 0;
    for(y=0;y<CAMERA_HEIGHT;y++){
        unsigned char *p=raw+y*row;p[0]=0;
        for(x=0;x<CAMERA_WIDTH;x++){
            u16 v=pixels[y*CAMERA_WIDTH+x];
            p[1+x*3]=((v>>11)&31)*255/31;
            p[2+x*3]=((v>>5)&63)*255/63;
            p[3+x*3]=(v&31)*255/31;
        }
    }
    packedlen=compressBound(rawlen);packed=malloc(packedlen);
    if(!packed||compress2(packed,&packedlen,raw,rawlen,Z_BEST_SPEED)!=Z_OK)goto done;
    f=fopen(path,"wb");if(!f)goto done;
    {
        static const unsigned char sig[8]={137,80,78,71,13,10,26,10};
        unsigned char h[13]={0};
        h[3]=CAMERA_WIDTH;h[7]=CAMERA_HEIGHT;h[8]=8;h[9]=2;
        if(fwrite(sig,1,8,f)!=8||!png_chunk(f,"IHDR",h,13)||
           !png_chunk(f,"IDAT",packed,(u32)packedlen)||!png_chunk(f,"IEND",NULL,0))goto done;
    }
    ok=1;
done:
    if(f)fclose(f);if(packed)free(packed);free(raw);return ok;
}
static int capture_photo_to_png(void){
    u16 *pixels=memalign(0x1000,CAMERA_RGB_BYTES);
    u32 bytes=0;Handle event=0;Result rc=0;
    int initialized=0,active=0,capturing=0,ok=0;
    mkdir("sdmc:/3ds",0777);mkdir("sdmc:/3ds/Fluxer3DS",0777);mkdir("sdmc:/3ds/Fluxer3DS/photos",0777);
    snprintf(captured_photo_path,sizeof(captured_photo_path),"sdmc:/3ds/Fluxer3DS/photos/photo-%lu.png",(unsigned long)osGetTime());
    if(!pixels){snprintf(home_status,sizeof(home_status),"Not enough memory for camera.");return 0;}
    memset(pixels,0,CAMERA_RGB_BYTES);
    rc=camInit();if(R_FAILED(rc))goto fail;initialized=1;
    rc=CAMU_SetSize(SELECT_OUT1,SIZE_CTR_TOP_LCD,CONTEXT_A);if(R_FAILED(rc))goto fail;
    rc=CAMU_SetOutputFormat(SELECT_OUT1,OUTPUT_RGB_565,CONTEXT_A);if(R_FAILED(rc))goto fail;
    CAMU_SetNoiseFilter(SELECT_OUT1,true);CAMU_SetAutoExposure(SELECT_OUT1,true);
    CAMU_SetAutoWhiteBalance(SELECT_OUT1,true);CAMU_SetTrimming(PORT_CAM1,false);
    rc=CAMU_GetMaxBytes(&bytes,CAMERA_WIDTH,CAMERA_HEIGHT);if(R_FAILED(rc)||!bytes)goto fail;
    rc=CAMU_SetTransferBytes(PORT_CAM1,bytes,CAMERA_WIDTH,CAMERA_HEIGHT);if(R_FAILED(rc))goto fail;
    rc=CAMU_Activate(SELECT_OUT1);if(R_FAILED(rc))goto fail;active=1;
    rc=CAMU_ClearBuffer(PORT_CAM1);if(R_FAILED(rc))goto fail;
    rc=CAMU_StartCapture(PORT_CAM1);if(R_FAILED(rc))goto fail;capturing=1;
    rc=CAMU_SetReceiving(&event,pixels,PORT_CAM1,CAMERA_RGB_BYTES,(s16)bytes);if(R_FAILED(rc))goto fail;
    rc=svcWaitSynchronization(event,300000000ULL);if(R_FAILED(rc))goto fail;
    CAMU_PlayShutterSound(SHUTTER_SOUND_TYPE_NORMAL);
    ok=save_camera_png(pixels,captured_photo_path);
    if(!ok)snprintf(home_status,sizeof(home_status),"Could not save camera photo.");
    goto done;
fail:
    snprintf(home_status,sizeof(home_status),"Camera error: 0x%08lX",(unsigned long)rc);
done:
    if(event)svcCloseHandle(event);if(capturing)CAMU_StopCapture(PORT_CAM1);
    if(active)CAMU_Activate(SELECT_NONE);if(initialized)camExit();free(pixels);return ok;
}
static size_t attachment_discard_response(char *ptr,size_t size,size_t count,void *userdata){
    (void)ptr;(void)userdata;
    if(size && count>(size_t)-1/size)return 0;
    return size*count;
}
static void upload_attachment_path(const char *path){
    CURL *easy=NULL;curl_mime *mime=NULL;curl_mimepart *part;
    struct curl_slist *headers=NULL;struct stat st;
    char id[32],url[512],auth[TOKEN_MAX+24],meta[64];long status=0;
    int count=active_is_dm?dm_count:channel_count;const char *type="application/octet-stream",*ext;
    if(active_channel<0||active_channel>=count){snprintf(home_status,sizeof(home_status),"Open a chat first.");return;}
    {ChatItem *it=active_is_dm?&dm_items[active_channel]:&channel_items[active_channel];snprintf(id,sizeof(id),"%s",it->id);}
    if(stat(path,&st)!=0||!S_ISREG(st.st_mode)){snprintf(home_status,sizeof(home_status),"Cannot read selected file.");return;}
    if(st.st_size<=0||st.st_size>ATTACH_FILE_LIMIT){snprintf(home_status,sizeof(home_status),"File limit: 24,999,999 bytes.");return;}
    ext=strrchr(path,'.');
    if(ext){
        if(!strcasecmp(ext,".jpg")||!strcasecmp(ext,".jpeg"))type="image/jpeg";
        else if(!strcasecmp(ext,".png"))type="image/png";
        else if(!strcasecmp(ext,".png"))type="image/png";
        else if(!strcasecmp(ext,".gif"))type="image/gif";
        else if(!strcasecmp(ext,".webp"))type="image/webp";
        else if(!strcasecmp(ext,".mp4"))type="video/mp4";
        else if(!strcasecmp(ext,".mov"))type="video/quicktime";
        else if(!strcasecmp(ext,".webm"))type="video/webm";
        else if(!strcasecmp(ext,".mp3"))type="audio/mpeg";
        else if(!strcasecmp(ext,".wav"))type="audio/wav";
        else if(!strcasecmp(ext,".ogg"))type="audio/ogg";
        else if(!strcasecmp(ext,".m4a"))type="audio/mp4";
        else if(!strcasecmp(ext,".pdf"))type="application/pdf";
        else if(!strcasecmp(ext,".txt"))type="text/plain";
    }
    snprintf(url,sizeof(url),"%s/channels/%s/messages",API_BASE,id);
    snprintf(auth,sizeof(auth),"Authorization: Bearer %s",session_token);
    snprintf(meta,sizeof(meta),"{\"content\":\"\"}");
    easy=curl_easy_init();if(!easy){snprintf(home_status,sizeof(home_status),"Upload client unavailable.");return;}
    headers=curl_slist_append(headers,"Accept: application/json");
    if(headers)headers=curl_slist_append(headers,auth);
    mime=curl_mime_init(easy);
    if(!headers||!mime){snprintf(home_status,sizeof(home_status),"Could not prepare upload.");goto end;}
    part=curl_mime_addpart(mime);
    if(!part||curl_mime_name(part,"payload_json")||curl_mime_data(part,meta,CURL_ZERO_TERMINATED)){snprintf(home_status,sizeof(home_status),"Could not prepare message.");goto end;}
    part=curl_mime_addpart(mime);
    if(!part||curl_mime_name(part,"files[0]")||curl_mime_filedata(part,path)||curl_mime_type(part,type)){snprintf(home_status,sizeof(home_status),"Could not attach file.");goto end;}
    curl_easy_setopt(easy,CURLOPT_URL,url);curl_easy_setopt(easy,CURLOPT_HTTPHEADER,headers);
    curl_easy_setopt(easy,CURLOPT_MIMEPOST,mime);
    curl_easy_setopt(easy,CURLOPT_WRITEFUNCTION,attachment_discard_response);
    curl_easy_setopt(easy,CURLOPT_USERAGENT,"Fluxer3DS/0.4");
    curl_easy_setopt(easy,CURLOPT_CAINFO,"sdmc:/3ds/Fluxer3DS/data/ssl/cacert.pem");
    curl_easy_setopt(easy,CURLOPT_NOSIGNAL,1L);curl_easy_setopt(easy,CURLOPT_CONNECTTIMEOUT,25L);
    curl_easy_setopt(easy,CURLOPT_TIMEOUT,180L);curl_easy_setopt(easy,CURLOPT_SSLVERSION,CURL_SSLVERSION_TLSv1_2);
    curl_easy_setopt(easy,CURLOPT_SSL_VERIFYPEER,1L);curl_easy_setopt(easy,CURLOPT_SSL_VERIFYHOST,2L);
    {CURLcode cc=curl_easy_perform(easy);if(cc!=CURLE_OK){snprintf(home_status,sizeof(home_status),"Upload failed: %.90s",curl_easy_strerror(cc));goto end;}}
    if(curl_easy_getinfo(easy,CURLINFO_RESPONSE_CODE,&status)!=CURLE_OK){snprintf(home_status,sizeof(home_status),"No upload response.");goto end;}
    if(status==200||status==201||status==204)snprintf(home_status,sizeof(home_status),"File sent successfully.");
    else snprintf(home_status,sizeof(home_status),"Upload rejected: HTTP %ld",status);
end:
    if(mime)curl_mime_free(mime);if(headers)curl_slist_free_all(headers);if(easy)curl_easy_cleanup(easy);
}

static size_t media_file_write(void *ptr,size_t size,size_t count,void *userdata) {
    FILE *f=(FILE *)userdata;
    size_t bytes;
    if(size && count>(size_t)-1/size)return 0;
    bytes=size*count;
    if(ftell(f)<0 || (unsigned long)ftell(f)+bytes>8UL*1024UL*1024UL)return 0;
    return fwrite(ptr,1,bytes,f);
}
static int download_media_file(const char *url,const char *path) {
    CURL *easy=NULL;
    FILE *f=NULL;
    CURLcode cc;
    long status=0;
    int ok=0;
    mkdir("sdmc:/3ds",0777);
    mkdir("sdmc:/3ds/Fluxer3DS",0777);
    mkdir("sdmc:/3ds/Fluxer3DS/cache",0777);
    f=fopen(path,"wb");
    if(!f)return 0;
    easy=curl_easy_init();
    if(!easy)goto done;
    curl_easy_setopt(easy,CURLOPT_URL,url);
    curl_easy_setopt(easy,CURLOPT_WRITEFUNCTION,media_file_write);
    curl_easy_setopt(easy,CURLOPT_WRITEDATA,f);
    curl_easy_setopt(easy,CURLOPT_FOLLOWLOCATION,1L);
    curl_easy_setopt(easy,CURLOPT_USERAGENT,"Fluxer3DS/0.5");
    curl_easy_setopt(easy,CURLOPT_CAINFO,"sdmc:/3ds/Fluxer3DS/data/ssl/cacert.pem");
    curl_easy_setopt(easy,CURLOPT_NOSIGNAL,1L);
    curl_easy_setopt(easy,CURLOPT_CONNECTTIMEOUT,20L);
    curl_easy_setopt(easy,CURLOPT_TIMEOUT,90L);
    curl_easy_setopt(easy,CURLOPT_SSLVERSION,CURL_SSLVERSION_TLSv1_2);
    curl_easy_setopt(easy,CURLOPT_SSL_VERIFYPEER,1L);
    curl_easy_setopt(easy,CURLOPT_SSL_VERIFYHOST,2L);
    cc=curl_easy_perform(easy);
    if(cc!=CURLE_OK) {
        snprintf(home_status,sizeof(home_status),"Media download failed: %.70s",curl_easy_strerror(cc));
        goto done;
    }
    if(curl_easy_getinfo(easy,CURLINFO_RESPONSE_CODE,&status)!=CURLE_OK||status<200||status>=300) {
        snprintf(home_status,sizeof(home_status),"Media download HTTP %ld",status);
        goto done;
    }
    ok=1;
done:
    if(easy)curl_easy_cleanup(easy);
    if(f)fclose(f);
    if(!ok)remove(path);
    return ok;
}
static void close_media_viewer(void) {
    media_viewer_open=0;
    camera_preview_stop();
    if(media_texture.valid)image_texture_free(&media_texture);
    gif_player_close(&media_gif);
    snprintf(home_status,sizeof(home_status),"Returned to chat.");
}
static void open_image_attachment(int message_index,int attachment_index) {
    struct stat st;
    char path[256];
    ChatAttachment *att;
    if(message_index<0||message_index>=message_count)return;
    if(attachment_index<0||attachment_index>=message_items[message_index].attachment_count)return;
    att=&message_items[message_index].attachments[attachment_index];
    if(!att->url[0])return;
    if(att->is_video) {
        snprintf(home_status,sizeof(home_status),"Video player is not integrated yet.");
        return;
    }
    if(att->is_audio) {
        snprintf(home_status,sizeof(home_status),"Audio detected. Playback is not integrated yet.");
        return;
    }
    if(!att->is_image) {
        if(att->is_video)
            snprintf(home_status,sizeof(home_status),"Video detected. Decoder is not integrated yet.");
        else
            snprintf(home_status,sizeof(home_status),"This file type has no viewer yet.");
        return;
    }
    snprintf(path,sizeof(path),"sdmc:/3ds/Fluxer3DS/cache/%s-%d.img",
             message_items[message_index].id[0]?message_items[message_index].id:"image",attachment_index);
    snprintf(home_status,sizeof(home_status),"Loading image...");
    if(stat(path,&st)!=0||st.st_size<=0) {
        if(!download_media_file(att->url,path))return;
    }
    if(media_texture.valid)image_texture_free(&media_texture);
    gif_player_close(&media_gif);
    {
        const char *ext=strrchr(path,'.');
        const char *name_ext=strrchr(att->name,'.');
        if((ext&&strcasecmp(ext,".gif")==0) ||
           (name_ext&&strcasecmp(name_ext,".gif")==0) ||
           (att->mime[0]&&strcasecmp(att->mime,"image/gif")==0)) {
            if(!gif_player_open(path,&media_gif)) {
                snprintf(home_status,sizeof(home_status),"GIF unsupported: max 400x240, 30 frames, 8 MB.");
                return;
            }
        } else if(!image_load_from_file(path,&media_texture)) {
            remove(path);
            snprintf(home_status,sizeof(home_status),"Image format or size not supported (max 8 MB, 1024px).");
            return;
        }
    }
    snprintf(media_viewer_name,sizeof(media_viewer_name),"%s",att->name[0]?att->name:"Image attachment");
    media_viewer_open=1;
    chat_cursor_enabled=0;
    snprintf(home_status,sizeof(home_status),"Image opened. Press B to return.");
}

static void open_attachment_menu(void){attachment_browser=1;attachment_selection=0;attachment_offset=0;}

static void send_chat_message(void) {
    /* Keep request storage off the small 3DS application stack. */
    static char escaped[INPUT_MAX*2];
    static char body[INPUT_MAX*2+64];
    static char path[128];
    static char detail[128];
    static char response[16384];
    static char sent_content[INPUT_MAX];
    static char channel_id[32];
    u32 code=0;
    Result rc;
    int item_count=active_is_dm?dm_count:channel_count;
    if(active_channel<0||active_channel>=item_count) {
        snprintf(home_status,sizeof(home_status),"No channel is selected.");
        return;
    }
    {
        ChatItem *item=active_is_dm?&dm_items[active_channel]:&channel_items[active_channel];
        if(!item->id[0]) {
            snprintf(home_status,sizeof(home_status),"This channel has no valid ID.");
            return;
        }
        snprintf(channel_id,sizeof(channel_id),"%s",item->id);
    }
    if(!message_draft[0]) {
        snprintf(home_status,sizeof(home_status),"Write a message first.");
        return;
    }
    snprintf(sent_content,sizeof(sent_content),"%s",message_draft);
    if(!json_escape(sent_content,escaped,sizeof(escaped))) {
        snprintf(home_status,sizeof(home_status),"Message could not be encoded.");
        return;
    }
    snprintf(body,sizeof(body),"{\"content\":\"%s\"}",escaped);
    snprintf(path,sizeof(path),"/channels/%s/messages",channel_id);
    response[0]='\\0';
    detail[0]='\\0';
    rc=api_request(HTTPC_METHOD_POST,path,body,session_token,NULL,response,sizeof(response),&code,detail,sizeof(detail));
    memset(escaped,0,sizeof(escaped));
    memset(body,0,sizeof(body));
    if(R_FAILED(rc)||(code!=200&&code!=201)) {
        snprintf(home_status,sizeof(home_status),"Send failed: HTTP %lu",(unsigned long)code);
        if(detail[0]) snprintf(home_status,sizeof(home_status),"Send failed: %.110s",detail);
        memset(sent_content,0,sizeof(sent_content));
        return;
    }

    /* Do not issue a second HTTPS request inside the send action.
       Add the confirmed message locally; reopening the channel refreshes history. */
    if(message_count>=MAX_MESSAGES) {
        memmove(&message_items[0],&message_items[1],
                sizeof(ChatMessage)*(MAX_MESSAGES-1));
        message_count=MAX_MESSAGES-1;
    }
    {
        ChatMessage sent;
        memset(&sent,0,sizeof(sent));
        json_string(response,"id",sent.id,sizeof(sent.id));
        snprintf(sent.author,sizeof(sent.author),"%s",
                 account_name[0]?account_name:"You");
        snprintf(sent.content,sizeof(sent.content),"%s",sent_content);
        if(message_count<MAX_MESSAGES) {
            message_items[message_count++]=sent;
        } else {
            memmove(&message_items[0],&message_items[1],
                    sizeof(ChatMessage)*(MAX_MESSAGES-1));
            message_items[MAX_MESSAGES-1]=sent;
        }
        sort_messages_oldest_first();
    }
    memset(message_draft,0,sizeof(message_draft));
    memset(sent_content,0,sizeof(sent_content));
    list_offset=0;
    snprintf(home_status,sizeof(home_status),"Message sent.");
}

/* ---------------------------------------------------------
   NETWORK - libcurl + mbedTLS
   --------------------------------------------------------- */

typedef struct {
    char *data;
    size_t capacity;
    size_t used;
} ResponseBuffer;

static size_t fluxer_curl_write_callback(
    char *ptr, size_t size, size_t nmemb, void *userdata)
{
    ResponseBuffer *buffer = (ResponseBuffer *)userdata;
    size_t bytes;

    if (!buffer || !buffer->data || size == 0 ||
        nmemb > ((size_t)-1) / size)
        return 0;

    bytes = size * nmemb;

    if (bytes > buffer->capacity - buffer->used - 1)
        return 0;

    memcpy(buffer->data + buffer->used, ptr, bytes);
    buffer->used += bytes;
    buffer->data[buffer->used] = '\0';

    return bytes;
}

static int append_curl_header(
    struct curl_slist **headers, const char *value)
{
    struct curl_slist *next;

    next = curl_slist_append(*headers, value);
    if (!next)
        return 0;

    *headers = next;
    return 1;
}

static Result init_network(void)
{
    Result rc;

    soc_buffer = (u32 *)memalign(SOC_ALIGN, SOC_BUFFERSIZE);

    if (!soc_buffer)
        return -1;

    rc = socInit(soc_buffer, SOC_BUFFERSIZE);

    if (R_FAILED(rc)) {
        free(soc_buffer);
        soc_buffer = NULL;
        return rc;
    }

    /*
       mbedTLS in devkitPro's 3DS port obtains secure random bytes
       through the 3DS SSL service. Start it before any TLS request.
    */
    rc = sslcInit(0);
    if (R_FAILED(rc)) {
        socExit();
        free(soc_buffer);
        soc_buffer = NULL;
        return rc;
    }
    sslc_ready = 1;

    /* libcurl uses libctru sockets and mbedTLS on the 3DS. */
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        sslcExit();
        sslc_ready = 0;
        socExit();
        free(soc_buffer);
        soc_buffer = NULL;
        return -1;
    }

    network_ready = 1;
    return 0;
}

static void cleanup_network(void)
{
    if (network_ready) {
        curl_global_cleanup();
        network_ready = 0;
    }

    if (sslc_ready) {
        sslcExit();
        sslc_ready = 0;
    }

    if (soc_buffer) {
        socExit();
        free(soc_buffer);
        soc_buffer = NULL;
    }
}

static Result api_request(
    HTTPC_RequestMethod method,
    const char *path,
    const char *body,
    const char *auth_token,
    const char *captcha_token,
    char *response,
    size_t response_size,
    u32 *http_status,
    char *detail,
    size_t detail_size)
{
    CURL *easy = NULL;
    CURLcode cc;
    struct curl_slist *headers = NULL;
    char url[512];
    static char auth_header[TOKEN_MAX + 16];
    static char captcha_header[4200];
    ResponseBuffer output;
    char curl_error[CURL_ERROR_SIZE];
    long status = 0;
    long os_error = 0;
    long verify_result = 0;
    Result result = -1;

    if (detail && detail_size)
        detail[0] = '\0';

    if (!network_ready || !path || !response ||
        response_size < 2) {
        set_error(detail, detail_size, "Invalid request", -1);
        return -1;
    }

    snprintf(url, sizeof(url), "%s%s", API_BASE, path);
    response[0] = '\0';

    if (http_status)
        *http_status = 0;

    output.data = response;
    output.capacity = response_size;
    output.used = 0;
    curl_error[0] = '\0';

    easy = curl_easy_init();
    if (!easy) {
        if (detail && detail_size)
            snprintf(detail, detail_size, "Could not create HTTPS client");
        goto done;
    }

    if (!append_curl_header(&headers, "Accept: application/json")) {
        if (detail && detail_size)
            snprintf(detail, detail_size, "Could not create HTTP headers");
        goto done;
    }

    if (auth_token && auth_token[0]) {
        snprintf(auth_header, sizeof(auth_header),
                 "Authorization: Bearer %s", auth_token);
        if (!append_curl_header(&headers, auth_header)) {
            if (detail && detail_size)
                snprintf(detail, detail_size, "Could not create authorization header");
            goto done;
        }
    }

    if (captcha_token && captcha_token[0]) {
        snprintf(captcha_header, sizeof(captcha_header),
                 "X-Captcha-Token: %s", captcha_token);
        if (!append_curl_header(&headers, captcha_header)) {
            if (detail && detail_size)
                snprintf(detail, detail_size, "Could not create CAPTCHA header");
            goto done;
        }
    }

    if (body) {
        if (!append_curl_header(&headers,
                                "Content-Type: application/json")) {
            if (detail && detail_size)
                snprintf(detail, detail_size, "Could not create content-type header");
            goto done;
        }
    }

#define CURL_SETOPT(option, value) do { \
        cc = curl_easy_setopt(easy, option, value); \
        if (cc != CURLE_OK) { \
            if (detail && detail_size) \
                snprintf(detail, detail_size, "%s: %s", \
                         #option, curl_easy_strerror(cc)); \
            goto done; \
        } \
    } while (0)

    CURL_SETOPT(CURLOPT_URL, url);
    CURL_SETOPT(CURLOPT_HTTPHEADER, headers);
    CURL_SETOPT(CURLOPT_WRITEFUNCTION, fluxer_curl_write_callback);
    CURL_SETOPT(CURLOPT_WRITEDATA, &output);
    CURL_SETOPT(CURLOPT_USERAGENT, "Fluxer3DS/0.4");
    CURL_SETOPT(CURLOPT_ERRORBUFFER, curl_error);
    CURL_SETOPT(CURLOPT_CAINFO, "sdmc:/3ds/Fluxer3DS/data/ssl/cacert.pem");
    CURL_SETOPT(CURLOPT_NOSIGNAL, 1L);
    CURL_SETOPT(CURLOPT_CONNECTTIMEOUT, 25L);
    CURL_SETOPT(CURLOPT_TIMEOUT, 75L);

    /* Require modern TLS and keep certificate/hostname checks enabled. */
    CURL_SETOPT(CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_2);
    CURL_SETOPT(CURLOPT_SSL_VERIFYPEER, 1L);
    CURL_SETOPT(CURLOPT_SSL_VERIFYHOST, 2L);

    if (method == HTTPC_METHOD_POST) {
        CURL_SETOPT(CURLOPT_POST, 1L);
        if (body) {
            CURL_SETOPT(CURLOPT_POSTFIELDS, body);
            CURL_SETOPT(CURLOPT_POSTFIELDSIZE, (long)strlen(body));
        }
    } else {
        CURL_SETOPT(CURLOPT_HTTPGET, 1L);
    }

    cc = curl_easy_perform(easy);
    if (cc != CURLE_OK) {
        /* Some 3DS mbedTLS/libcurl builds report a shutdown error after the
           server has already sent a complete HTTP response. In that case
           the response is usable; do not discard a valid login/API reply. */
        curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &status);
        if (!(cc == CURLE_SSL_SHUTDOWN_FAILED &&
              status >= 200 && status < 600 && output.used > 0)) {
            curl_easy_getinfo(easy, CURLINFO_OS_ERRNO, &os_error);
            curl_easy_getinfo(easy, CURLINFO_SSL_VERIFYRESULT, &verify_result);
            if (detail && detail_size) {
                if (curl_error[0])
                    snprintf(detail, detail_size,
                             "HTTPS: %.72s (curl %d, OS %ld, cert %ld)",
                             curl_error, (int)cc, os_error, verify_result);
                else
                    snprintf(detail, detail_size,
                             "HTTPS: %s (curl %d, OS %ld, cert %ld)",
                             curl_easy_strerror(cc), (int)cc,
                             os_error, verify_result);
            }
            goto done;
        }
    }

    cc = curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &status);
    if (cc != CURLE_OK) {
        if (detail && detail_size)
            snprintf(detail, detail_size, "Reading HTTP status: %s",
                     curl_easy_strerror(cc));
        goto done;
    }

    if (http_status)
        *http_status = (u32)status;

    result = 0;

#undef CURL_SETOPT

done:
    if (headers)
        curl_slist_free_all(headers);
    if (easy)
        curl_easy_cleanup(easy);

    return result;
}

/* ---------------------------------------------------------
   NINTENDO 3DS KEYBOARD
   --------------------------------------------------------- */

static int keyboard_input(
    const char *hint,
    char *output,
    size_t output_size,
    int password_mode)
{
    SwkbdState keyboard;

    memset(output, 0, output_size);

    swkbdInit(
        &keyboard,
        SWKBD_TYPE_NORMAL,
        2,
        (int)output_size - 1
    );

    swkbdSetHintText(&keyboard, hint);

    if (password_mode) {
        swkbdSetPasswordMode(
            &keyboard, SWKBD_PASSWORD_HIDE);
    }

    SwkbdButton result = swkbdInputText(
        &keyboard, output, output_size);

    if (result != SWKBD_BUTTON_CONFIRM) {
        memset(output, 0, output_size);
        return 0;
    }

    return output[0] != '\0';
}

/* ---------------------------------------------------------
   ACCOUNT LOGIN
   --------------------------------------------------------- */

static void show_api_error(
    u32 http_status,
    const char *response)
{
    char error_code[96];

    error_code[0] = '\0';

    json_string(
        response, "code",
        error_code, sizeof(error_code));

    if (strcmp(error_code, "INVALID_EMAIL_OR_PASSWORD") == 0 ||
        strcmp(error_code, "INVALID_LOGIN_OR_PASSWORD") == 0) {
        snprintf(status_text, sizeof(status_text),
                 "Incorrect email or password.");
    }
    else if (strcmp(error_code, "CAPTCHA_REQUIRED") == 0 ||
             strcmp(error_code, "INVALID_CAPTCHA") == 0) {
        snprintf(status_text, sizeof(status_text),
                 "Fluxer requires CAPTCHA verification. "
                 "This flow is not implemented yet.");
    }
    else if (strcmp(error_code, "IP_AUTHORIZATION_REQUIRED") == 0) {
        snprintf(status_text, sizeof(status_text),
                 "Check your email to authorize this new IP. "
                 "Authorization polling is not implemented yet.");
    }
    else if (strcmp(error_code, "SSO_REQUIRED") == 0) {
        snprintf(status_text, sizeof(status_text),
                 "This account requires organization sign-in.");
    }
    else {
        snprintf(status_text, sizeof(status_text),
                 "Fluxer rejected login. HTTP %lu. %.65s",
                 (unsigned long)http_status,
                 error_code[0] ? error_code : "Unknown error");
    }

    app_state = 3;
}

static int accept_auth_response(
    const char *response)
{
    char token[TOKEN_MAX];
    char ticket[256];

    token[0] = '\0';
    ticket[0] = '\0';

    /*
       Normal successful login returns a token.
    */
    if (json_string(
            response, "token",
            token, sizeof(token))) {

        snprintf(session_token,
                 sizeof(session_token), "%s", token);

        memset(token, 0, sizeof(token));

        return 1;
    }

    /*
       MFA response returns mfa=true and a ticket.
    */
    if (strstr(response, "\"mfa\":true") ||
        strstr(response, "\"mfa\": true")) {

        if (json_string(
                response, "ticket",
                ticket, sizeof(ticket))) {

            snprintf(mfa_ticket,
                     sizeof(mfa_ticket), "%s", ticket);

            memset(ticket, 0, sizeof(ticket));

            app_state = 1;

            snprintf(status_text, sizeof(status_text),
                     "Enter your authenticator code.");

            return 2;
        }
    }

    return 0;
}

#define SESSION_DIR "sdmc:/3ds/Fluxer3DS"
#define SESSION_FILE SESSION_DIR "/session.dat"

static void delete_saved_session(void)
{
    remove(SESSION_FILE);
}

static int save_session_token(void)
{
    FILE *file;
    size_t len;
    if (!session_token[0]) return 0;
    len = strlen(session_token);
    if (len == 0 || len >= TOKEN_MAX || strchr(session_token, '\n') || strchr(session_token, '\r')) return 0;
    mkdir("sdmc:/3ds", 0777);
    mkdir(SESSION_DIR, 0777);
    file = fopen(SESSION_FILE, "wb");
    if (!file) return 0;
    if (fwrite(session_token, 1, len, file) != len) {
        fclose(file);
        delete_saved_session();
        return 0;
    }
    if (fclose(file) != 0) {
        delete_saved_session();
        return 0;
    }
    return 1;
}

static int load_session_token(void)
{
    FILE *file = fopen(SESSION_FILE, "rb");
    size_t len;
    int extra;
    if (!file) return 0;
    len = fread(session_token, 1, sizeof(session_token) - 1, file);
    extra = fgetc(file);
    fclose(file);
    session_token[len] = '\0';
    if (len == 0 || extra != EOF || strchr(session_token, '\n') || strchr(session_token, '\r')) {
        memset(session_token, 0, sizeof(session_token));
        delete_saved_session();
        return 0;
    }
    session_loaded_from_disk = 1;
    return 1;
}

static void verify_session(void)
{
    static char response[HTTP_BODY_MAX];
    char name[96];
    char detail[128];

    u32 http_status = 0;

    Result rc = api_request(
        HTTPC_METHOD_GET,
        "/users/@me",
        NULL,
        session_token,
        NULL,
        response,
        sizeof(response),
        &http_status,
        detail,
        sizeof(detail)
    );

    if (R_FAILED(rc)) {
        memset(session_token, 0, sizeof(session_token));

        snprintf(status_text, sizeof(status_text),
                 "Account check failed: %.100s", detail);

        app_state = 3;
        return;
    }

    if (http_status != 200) {
        if (http_status == 401 || http_status == 403) delete_saved_session();
        memset(session_token, 0, sizeof(session_token));

        snprintf(status_text, sizeof(status_text),
                 "Account check HTTP error: %lu",
                 (unsigned long)http_status);

        app_state = 3;
        return;
    }

    name[0] = '\0';

    if (!json_string(
            response, "global_name",
            name, sizeof(name)) &&
        !json_string(
            response, "username",
            name, sizeof(name))) {

        snprintf(name, sizeof(name),
                 "Fluxer account");
    }

    snprintf(account_name, sizeof(account_name),
             "%s", name);

    if (save_session_token())
        snprintf(status_text, sizeof(status_text), "Signed in. Login saved on SD card.");
    else
        snprintf(status_text, sizeof(status_text), "Signed in, but could not save login to SD card.");

    app_state = 2;
    load_home_data();
    /* Reveal the home screen after the account has been verified. */
    login_unzip_active = 1;
    login_unzip_started = osGetTime();
}

static void submit_password_login(void)
{
    char login[INPUT_MAX];
    char password[INPUT_MAX];

    char escaped_login[INPUT_MAX * 2];
    char escaped_password[INPUT_MAX * 2];

    static char response[HTTP_BODY_MAX];
    char detail[128];

    u32 http_status = 0;

    /*
       The JSON body is aligned for libctru's
       raw POST data function.
    */
    char body[INPUT_MAX * 4 + 128]
        __attribute__((aligned(4)));

    memset(login, 0, sizeof(login));
    memset(password, 0, sizeof(password));
    memset(body, 0, sizeof(body));

    snprintf(status_text, sizeof(status_text),
             "Enter your Fluxer email.");

    if (!keyboard_input(
            "Email address or username",
            login, sizeof(login), 0)) {
        snprintf(status_text, sizeof(status_text),
                 "Sign-in cancelled.");
        return;
    }

    snprintf(status_text, sizeof(status_text),
             "Enter your Fluxer password.");

    if (!keyboard_input(
            "Password",
            password, sizeof(password), 1)) {
        memset(login, 0, sizeof(login));

        snprintf(status_text, sizeof(status_text),
                 "Sign-in cancelled.");
        return;
    }

    if (!json_escape(
            login, escaped_login,
            sizeof(escaped_login)) ||
        !json_escape(
            password, escaped_password,
            sizeof(escaped_password))) {

        snprintf(status_text, sizeof(status_text),
                 "Could not prepare login data.");
        app_state = 3;
        goto cleanup;
    }

    snprintf(body, sizeof(body),
             "{\"login\":\"%s\",\"password\":\"%s\"}",
             escaped_login, escaped_password);

    snprintf(status_text, sizeof(status_text),
             "Contacting Fluxer securely...");

    Result rc = api_request(
        HTTPC_METHOD_POST,
        "/auth/login",
        body,
        NULL,
        NULL,
        response,
        sizeof(response),
        &http_status,
        detail,
        sizeof(detail)
    );

    if (R_FAILED(rc)) {
        snprintf(status_text, sizeof(status_text),
                 "Login request failed: %.110s", detail);
        app_state = 3;
        goto cleanup;
    }

    if (http_status == 400) {
        char error_code[96];
        error_code[0] = '\0';
        json_string(response, "code", error_code, sizeof(error_code));
        if (strcmp(error_code, "CAPTCHA_REQUIRED") == 0 ||
            strcmp(error_code, "INVALID_CAPTCHA") == 0) {
            if (!altcha_begin(response)) {
                snprintf(status_text, sizeof(status_text),
                         "Could not read Fluxer's CAPTCHA challenge.");
                app_state = 3;
                goto cleanup;
            }
            snprintf(pending_login_body, sizeof(pending_login_body), "%s", body);
            memset(pending_captcha_token, 0, sizeof(pending_captcha_token));
            snprintf(status_text, sizeof(status_text),
                     "Security check started. Please wait...");
            app_state = 4;
            goto cleanup;
        }
    }

    if (http_status != 200) {
        show_api_error(http_status, response);
        goto cleanup;
    }

    int result = accept_auth_response(response);

    if (result == 1) {
        verify_session();
    }
    else if (result == 2) {
        /* MFA screen will ask for the code. */
    }
    else {
        snprintf(status_text, sizeof(status_text),
                 "Unexpected response from Fluxer.");
        app_state = 3;
    }

cleanup:
    memset(login, 0, sizeof(login));
    memset(password, 0, sizeof(password));
    memset(escaped_login, 0, sizeof(escaped_login));
    memset(escaped_password, 0, sizeof(escaped_password));
    memset(body, 0, sizeof(body));
}

static void submit_mfa_code(void)
{
    char code[128];
    static char response[HTTP_BODY_MAX];
    char detail[128];

    char body[512]
        __attribute__((aligned(4)));

    u32 http_status = 0;

    memset(code, 0, sizeof(code));
    memset(body, 0, sizeof(body));

    if (!keyboard_input(
            "Authenticator code or backup code",
            code, sizeof(code), 0)) {
        snprintf(status_text, sizeof(status_text),
                 "MFA entry cancelled.");
        return;
    }

    char escaped_code[256];

    if (!json_escape(
            code, escaped_code,
            sizeof(escaped_code))) {
        snprintf(status_text, sizeof(status_text),
                 "Could not prepare MFA request.");
        goto cleanup;
    }

    snprintf(body, sizeof(body),
             "{\"ticket\":\"%s\",\"code\":\"%s\"}",
             mfa_ticket, escaped_code);

    snprintf(status_text, sizeof(status_text),
             "Checking authenticator code...");

    Result rc = api_request(
        HTTPC_METHOD_POST,
        "/auth/login/mfa/totp",
        body,
        NULL,
        NULL,
        response,
        sizeof(response),
        &http_status,
        detail,
        sizeof(detail)
    );

    if (R_FAILED(rc)) {
        snprintf(status_text, sizeof(status_text),
                 "MFA request failed: %.100s", detail);
        app_state = 3;
        goto cleanup;
    }

    if (http_status != 200) {
        show_api_error(http_status, response);
        goto cleanup;
    }

    int result = accept_auth_response(response);

    if (result == 1) {
        memset(mfa_ticket, 0, sizeof(mfa_ticket));
        verify_session();
    }
    else {
        snprintf(status_text, sizeof(status_text),
                 "MFA response was not recognized.");
        app_state = 3;
    }

cleanup:
    memset(code, 0, sizeof(code));
    memset(escaped_code, 0, sizeof(escaped_code));
    memset(body, 0, sizeof(body));
}

/* ---------------------------------------------------------
   GRAPHICS
   --------------------------------------------------------- */

static void draw_text(
    const char *value,
    float x, float y,
    float scale, u32 color)
{
    C2D_Text text;
    char safe_text[768];
    size_t in = 0, out = 0;

    /*
       The 3DS system font does not contain every Unicode glyph.
       Keep ASCII, transliterate common accented Latin letters, and
       replace each other valid UTF-8 character with '?' so a fancy
       server name can never break text parsing or tile navigation.
    */
    if (!value) value = "";
    while (value[in] && out + 2 < sizeof(safe_text)) {
        unsigned char c = (unsigned char)value[in];
        unsigned int cp;
        size_t bytes;
        if (c < 0x80) {
            safe_text[out++] = (char)c;
            in++;
            continue;
        }
        if ((c & 0xE0) == 0xC0 && value[in+1] &&
            (((unsigned char)value[in+1] & 0xC0) == 0x80)) {
            cp = ((c & 0x1F) << 6) | ((unsigned char)value[in+1] & 0x3F);
            bytes = 2;
        } else if ((c & 0xF0) == 0xE0 && value[in+1] && value[in+2] &&
                   (((unsigned char)value[in+1] & 0xC0) == 0x80) &&
                   (((unsigned char)value[in+2] & 0xC0) == 0x80)) {
            cp = ((c & 0x0F) << 12) |
                 (((unsigned char)value[in+1] & 0x3F) << 6) |
                 ((unsigned char)value[in+2] & 0x3F);
            bytes = 3;
        } else if ((c & 0xF8) == 0xF0 && value[in+1] && value[in+2] && value[in+3] &&
                   (((unsigned char)value[in+1] & 0xC0) == 0x80) &&
                   (((unsigned char)value[in+2] & 0xC0) == 0x80) &&
                   (((unsigned char)value[in+3] & 0xC0) == 0x80)) {
            cp = ((c & 0x07) << 18) |
                 (((unsigned char)value[in+1] & 0x3F) << 12) |
                 (((unsigned char)value[in+2] & 0x3F) << 6) |
                 ((unsigned char)value[in+3] & 0x3F);
            bytes = 4;
        } else {
            /* Skip malformed UTF-8 bytes instead of displaying replacement marks. */
            in++;
            continue;
        }
        in += bytes;
        switch (cp) {
            case 0x00C0: case 0x00C1: case 0x00C2: case 0x00C3:
            case 0x00C4: case 0x00C5: case 0x0100: case 0x0102:
            case 0x0104: safe_text[out++] = 'A'; break;
            case 0x00E0: case 0x00E1: case 0x00E2: case 0x00E3:
            case 0x00E4: case 0x00E5: case 0x0101: case 0x0103:
            case 0x0105: safe_text[out++] = 'a'; break;
            case 0x00C7: case 0x0106: case 0x010C: safe_text[out++] = 'C'; break;
            case 0x00E7: case 0x0107: case 0x010D: safe_text[out++] = 'c'; break;
            case 0x00C8: case 0x00C9: case 0x00CA: case 0x00CB:
            case 0x0112: case 0x0116: case 0x0118: safe_text[out++] = 'E'; break;
            case 0x00E8: case 0x00E9: case 0x00EA: case 0x00EB:
            case 0x0113: case 0x0117: case 0x0119: safe_text[out++] = 'e'; break;
            case 0x00CC: case 0x00CD: case 0x00CE: case 0x00CF:
            case 0x012A: case 0x012E: safe_text[out++] = 'I'; break;
            case 0x00EC: case 0x00ED: case 0x00EE: case 0x00EF:
            case 0x012B: case 0x012F: safe_text[out++] = 'i'; break;
            case 0x00D1: case 0x0143: case 0x0147: safe_text[out++] = 'N'; break;
            case 0x00F1: case 0x0144: case 0x0148: safe_text[out++] = 'n'; break;
            case 0x00D2: case 0x00D3: case 0x00D4: case 0x00D5:
            case 0x00D6: case 0x00D8: case 0x014C: safe_text[out++] = 'O'; break;
            case 0x00F2: case 0x00F3: case 0x00F4: case 0x00F5:
            case 0x00F6: case 0x00F8: case 0x014D: safe_text[out++] = 'o'; break;
            case 0x00D9: case 0x00DA: case 0x00DB: case 0x00DC:
            case 0x016A: case 0x0172: safe_text[out++] = 'U'; break;
            case 0x00F9: case 0x00FA: case 0x00FB: case 0x00FC:
            case 0x016B: case 0x0173: safe_text[out++] = 'u'; break;
            case 0x00DD: case 0x0178: safe_text[out++] = 'Y'; break;
            case 0x00FD: case 0x00FF: safe_text[out++] = 'y'; break;
            case 0x00DF: safe_text[out++] = 's'; safe_text[out++] = 's'; break;
            case 0x00C6: safe_text[out++] = 'A'; safe_text[out++] = 'E'; break;
            case 0x00E6: safe_text[out++] = 'a'; safe_text[out++] = 'e'; break;
            case 0x0152: safe_text[out++] = 'O'; safe_text[out++] = 'E'; break;
            case 0x0153: safe_text[out++] = 'o'; safe_text[out++] = 'e'; break;
            /* Unsupported glyphs (emoji, CJK, symbols) are omitted cleanly. */
            default: break;
        }
    }
    safe_text[out] = '\0';

    C2D_TextFontParse(&text, ui_font, text_buffer, safe_text);
    /* Keep each parsed label in the shared frame buffer until frame end. */
    C2D_DrawText(&text, C2D_WithColor, x, y, 0.5f, scale, scale, color);
}

static void draw_wrapped_status(const char *value, float x, float y,
                                float scale, u32 color)
{
    const char *p = value ? value : "";
    int line = 0;
    const int max_chars = 40;
    const int max_lines = 5;

    while (*p && line < max_lines) {
        char part[48];
        const char *start = p;
        int n = 0;
        int last_space = -1;

        while (*p && *p != '\\n' && n < max_chars) {
            if (*p == ' ') last_space = n;
            p++;
            n++;
        }

        if (*p && *p != '\\n' && n == max_chars && last_space > 0) {
            n = last_space;
            p = start + n;
        }

        while (n > 0 && start[n - 1] == ' ') n--;
        if (n >= (int)sizeof(part)) n = (int)sizeof(part) - 1;
        memcpy(part, start, (size_t)n);
        part[n] = '\\0';

        if (line == max_lines - 1 && p[0] && p[0] != '\\n' && n > 3) {
            part[n - 3] = '.';
            part[n - 2] = '.';
            part[n - 1] = '.';
        }

        draw_text(part, x, y + (float)line * 11.0f, scale, color);
        line++;
        if (*p == ' ') p++;
        else if (*p == '\\n') p++;
    }
}

static void draw_aero_background(int width, int height) {
    int y;
    /* A small, cheap blue-to-aqua gradient: no textures or large assets. */
    for (y=0; y<height; y+=12) {
        int t=(y*100)/height;
        int r= (u8)(116 + (t*48)/100);
        int g= (u8)(198 + (t*43)/100);
        int b= (u8)(226 + (t*25)/100);
        C2D_DrawRectSolid(0,(float)y,0.5f,(float)width,12.5f,theme_color(r,g,b,255));
    }
    /* Subtle sky-glow bands. */
    C2D_DrawRectSolid(0,0,0.4f,(float)width,3,theme_color(255,255,255,100));
    C2D_DrawRectSolid(0,(float)(height-5),0.4f,(float)width,5,theme_color(25,111,151,35));
}
static void draw_aero_panel(float x,float y,float w,float h) {
    /* Layered shadow, pale bevel and glass highlight give panels a little lift. */
    C2D_DrawRectSolid(x+3,y+5,0.55f,w,h,theme_color(16,73,105,72));
    C2D_DrawRectSolid(x+1,y+2,0.48f,w,h,theme_color(103,174,194,105));
    C2D_DrawRectSolid(x,y,0.40f,w,h,theme_color(235,250,253,245));
    C2D_DrawRectSolid(x+2,y+2,0.30f,w-4,h*0.38f,theme_color(255,255,255,125));
    C2D_DrawRectSolid(x+2,y+2,0.25f,w-4,1,theme_color(255,255,255,220));
    C2D_DrawRectSolid(x+2,y+2,0.25f,1,h-4,theme_color(255,255,255,175));
    C2D_DrawRectSolid(x+2,y+h-3,0.30f,w-4,1,theme_color(105,169,190,100));
}
static void draw_aero_button(float x,float y,float w,float h,const char *label,u32 base) {
    /* A visible lower extrusion plus a bright top bevel makes it feel raised. */
    C2D_DrawRectSolid(x+3,y+5,0.55f,w,h,theme_color(12,69,101,95));
    C2D_DrawRectSolid(x+1,y+2,0.48f,w,h,theme_color(79,151,177,145));
    C2D_DrawRectSolid(x,y,0.40f,w,h,base);
    C2D_DrawRectSolid(x+2,y+2,0.30f,w-4,h*0.43f,theme_color(255,255,255,105));
    C2D_DrawRectSolid(x+2,y+2,0.25f,w-4,1,theme_color(255,255,255,220));
    C2D_DrawRectSolid(x+2,y+2,0.25f,1,h-4,theme_color(255,255,255,150));
    C2D_DrawRectSolid(x+2,y+h-3,0.30f,w-4,1,theme_color(16,83,116,105));
    draw_text(label,x+12,y+h*0.30f,0.40f,theme_color(255,255,255,255));
}
static void draw_zip_cloth(float x,float y,float w,float h) {
    int i;
    C2D_DrawRectSolid(x+3,y+4,0.5f,w,h,theme_color(17,76,100,75));
    C2D_DrawRectSolid(x,y,0.4f,w,h,theme_color(54,137,157,255));
    for(i=0;i<10;i++) C2D_DrawRectSolid(x+5,y+8+i*11,0.3f,w-10,1,theme_color(130,196,205,55));
    C2D_DrawRectSolid(x+5,y+5,0.2f,w-10,2,theme_color(191,231,231,255));
    C2D_DrawRectSolid(x+5,y+h-7,0.2f,w-10,2,theme_color(25,91,111,255));
    C2D_DrawRectSolid(x+6,y+6,0.2f,2,h-12,theme_color(190,230,230,255));
    C2D_DrawRectSolid(x+w-8,y+6,0.2f,2,h-12,theme_color(25,91,111,255));
    C2D_DrawRectSolid(x+12,y+h*0.70f,0.2f,w-24,7,theme_color(28,88,107,255));
    for(i=0;i<(int)(w-32);i+=8) {
        C2D_DrawRectSolid(x+16+i,y+h*0.70f,0.1f,4,3,theme_color(222,240,235,255));
        C2D_DrawRectSolid(x+20+i,y+h*0.70f+4,0.1f,4,3,theme_color(116,169,178,255));
    }
    C2D_DrawRectSolid(x+w*0.48f,y+h*0.70f-5,0.0f,18,17,theme_color(218,231,226,255));
    C2D_DrawRectSolid(x+w*0.48f+4,y+h*0.70f-2,0.0f,10,11,theme_color(104,140,146,255));
    C2D_DrawRectSolid(x+w*0.48f+8,y+h*0.70f+10,0.0f,3,10,theme_color(218,231,226,255));
}
static void draw_unzip_overlay(void) {
    float t=(float)(osGetTime()-login_unzip_started)/850.0f;
    float shift;
    int i;
    if(t>=1.0f) { login_unzip_active=0; return; }
    if(t<0.0f)t=0.0f;
    shift=t*176.0f;
    C2D_DrawRectSolid(-shift,0,0.05f,160,240,theme_color(54,137,157,255));
    C2D_DrawRectSolid(160+shift,0,0.05f,160,240,theme_color(54,137,157,255));
    for(i=0;i<18;i++) {
        float yy=(float)(i*14);
        C2D_DrawRectSolid(-shift+5,yy,0.0f,150,1,theme_color(160,211,216,90));
        C2D_DrawRectSolid(165+shift,yy,0.0f,150,1,theme_color(160,211,216,90));
    }
    if(t<0.78f) {
        int alpha=(int)(255.0f*(1.0f-t/0.78f));
        C2D_DrawRectSolid(157,0,0.0f,6,240,theme_color(27,81,100,(u8)alpha));
        for(i=4;i<236;i+=9) C2D_DrawRectSolid(157,(float)i,0.0f,6,4,theme_color(229,239,229,(u8)alpha));
        C2D_DrawRectSolid(151,118.0f-t*105.0f,0.0f,18,18,theme_color(224,235,227,(u8)alpha));
    }
}
static void draw_aero_tile(float x,float y,float w,float h,const char *symbol,const char *name,int selected) {
    u32 face=selected?theme_color(58,169,205,255):theme_color(225,247,251,245);
    u32 ink=selected?C2D_Color32(255,255,255,255):COL_TEXT;
    /* Simple glossy tile; avoids the heavier discarded bevel pass. */
    C2D_DrawRectSolid(x+2,y+3,0.5f,w,h,theme_color(22,91,119,60));
    C2D_DrawRectSolid(x,y,0.4f,w,h,face);
    C2D_DrawRectSolid(x+2,y+2,0.3f,w-4,h*0.40f,selected?theme_color(255,255,255,75):theme_color(255,255,255,125));
    C2D_DrawRectSolid(x+7,y+7,0.2f,34,h-14,selected?theme_color(24,126,162,255):theme_color(151,216,231,255));
    draw_text(symbol,x+14,y+15,0.43f,C2D_Color32(255,255,255,255));
    draw_text(name,x+48,y+14,0.43f,ink);
}
static void render_bottom(void) {
    int i;
    draw_aero_background(320,240);
    draw_aero_panel(0,0,320,34);
    draw_text("fluxer",12,5,0.68f,COL_TEXT);
    draw_text("COMMUNITY CLIENT",155,9,0.34f,COL_TEXT);
    if(app_state==2)
        draw_aero_button(230,37,82,23,screen_state==4?"BACK":"SETTINGS",theme_color(104,112,184,255));
    if(app_state!=2) {
        if(app_state==0||app_state==3||app_state==4) {
            draw_zip_cloth(10,43,300,130);
            draw_text("Welcome to Fluxer",22,51,0.60f,theme_color(247,255,255,255));
            draw_text("Sign in to your real account.",22,82,0.42f,theme_color(220,244,246,255));
            draw_wrapped_status(status_text,22,111,0.34f,app_state==3?theme_color(255,211,211,255):theme_color(231,250,250,255));
            draw_aero_button(10,185,300,45,app_state==4?"Verifying security check...":"Sign in with email and password",app_state==4?theme_color(92,165,184,255):COL_ACCENT);
        } else if(app_state==1) {
            draw_zip_cloth(10,43,300,130);
            draw_text("Two-factor authentication",22,51,0.50f,theme_color(247,255,255,255));
            draw_text("Use your authenticator app",22,82,0.41f,theme_color(220,244,246,255));
            draw_wrapped_status(status_text,22,119,0.34f,theme_color(224,255,239,255));
            draw_aero_button(10,185,300,45,"Enter verification code",COL_ACCENT);
        }
        return;
    }
    if(screen_state==0||screen_state==1||screen_state==3) {
        int total=screen_state==0?guild_count+1:(screen_state==1?channel_count:friend_count);
        draw_text(screen_state==0?"YOUR COMMUNITIES":(screen_state==1?"COMMUNITY CHANNELS":"FRIENDS"),12,38,0.39f,theme_color(255,255,255,255));
        for(i=0;i<6&&list_offset+i<total;i++) {
            int idx=list_offset+i,col=i%2,row=i/2; float x=8+col*154,y=61+row*55; char label[72],symbol[8];
            if(screen_state==0) {
                if(idx==0) { snprintf(label,sizeof(label),"Friends"); snprintf(symbol,sizeof(symbol),"F"); }
                else { snprintf(label,sizeof(label),"%s",guild_items[idx-1].name); snprintf(symbol,sizeof(symbol),"C"); }
            } else if(screen_state==1) {
                /* Channel rows use the familiar channel-type glyphs, not text labels. */
                snprintf(label,sizeof(label),"%s",channel_items[idx].name);
                switch(channel_items[idx].type) {
                    case 0: snprintf(symbol,sizeof(symbol),"#"); break;
                    case 2: snprintf(symbol,sizeof(symbol),"VC"); break;
                    case 4: snprintf(symbol,sizeof(symbol),"DIR"); break;
                    case 5: snprintf(symbol,sizeof(symbol),"ANN"); break;
                    case 15: snprintf(symbol,sizeof(symbol),"FOR"); break;
                    case 16: snprintf(symbol,sizeof(symbol),"MED"); break;
                    default: snprintf(symbol,sizeof(symbol),"CH"); break;
                }
            } else { snprintf(label,sizeof(label),"%s",friend_items[idx].name); snprintf(symbol,sizeof(symbol),"@"); }
            draw_aero_tile(x,y,146,48,symbol,label,idx==selected_index);
        }
        draw_text("D-pad: move   A: open   B: back",8,224,0.24f,theme_color(255,255,255,255));
        draw_aero_button(264,216,22,20,"^",COL_ACCENT);
        draw_aero_button(289,216,22,20,"v",COL_ACCENT);
    } else if(screen_state==4) {
        draw_text("THEME SETTINGS",14,43,0.56f,COL_TEXT);
        draw_text("PRIMARY THEME COLOR",14,70,0.32f,COL_MUTED);
        draw_aero_button(14,82,132,25,"PRIMARY",theme_edit_target==0?COL_GREEN:COL_ACCENT);
        C2D_DrawRectSolid(158,82,0.1f,38,25,C2D_Color32(theme_primary[0],theme_primary[1],theme_primary[2],255));
        draw_text("SECONDARY THEME COLOR",14,115,0.32f,COL_MUTED);
        draw_aero_button(14,127,132,25,"SECONDARY",theme_edit_target==1?COL_GREEN:COL_ACCENT);
        C2D_DrawRectSolid(158,127,0.1f,38,25,C2D_Color32(theme_secondary[0],theme_secondary[1],theme_secondary[2],255));
        if(theme_wheel_open) {
            draw_theme_color_wheel();
            C2D_DrawRectSolid(205,157,0.1f,70,48,theme_edit_target?C2D_Color32(theme_secondary[0],theme_secondary[1],theme_secondary[2],255):C2D_Color32(theme_primary[0],theme_primary[1],theme_primary[2],255));
            draw_text("COLOR PREVIEW",205,211,0.27f,COL_MUTED);
        } else {
            draw_text("Tap a color square",72,177,0.42f,COL_TEXT);
            draw_text("to open its color wheel",72,198,0.32f,COL_MUTED);
        }
        draw_text("Touch wheel to choose",173,76,0.29f,COL_TEXT);
        draw_text("A: choose   B: back",14,229,0.30f,COL_TEXT);
    } else if(screen_state==2) {
        draw_text("MESSAGE COMPOSER",12,40,0.39f,theme_color(255,255,255,255));
        if(attachment_browser==5) {
            draw_text("CAMERA CONTROLS",12,40,0.43f,theme_color(255,255,255,255));
            draw_aero_panel(8,72,304,66);
            draw_text("Live preview is shown on the top screen.",18,84,0.34f,COL_TEXT);
            draw_text("Choose PHOTO to capture this frame.",18,108,0.31f,COL_MUTED);
            draw_aero_button(8,154,146,38,"PHOTO",attachment_selection==0?COL_GREEN:COL_ACCENT);
            draw_aero_button(166,154,146,38,"VIDEO",attachment_selection==1?COL_GREEN:COL_ACCENT);
            draw_aero_button(8,202,304,24,"CLOSE CAMERA",COL_RED);
            draw_text("VIDEO recording is not ready yet.",12,232,0.24f,COL_MUTED);
        } else if(attachment_browser==1) {
            draw_text("ATTACH TO THIS CHAT",12,40,0.39f,theme_color(255,255,255,255));
            draw_aero_button(8,70,304,38,"CAMERA: PHOTO / VIDEO",attachment_selection==0?COL_GREEN:COL_ACCENT);
            draw_aero_button(8,116,304,38,"BROWSE SD CARD",attachment_selection==1?COL_GREEN:COL_ACCENT);
            draw_aero_button(8,174,304,38,"CANCEL",attachment_selection==2?COL_GREEN:COL_RED);
            draw_text("Choose camera mode on next screen",12,222,0.30f,COL_TEXT);
        } else if(attachment_browser==4) {
            draw_text("CAMERA",12,40,0.42f,theme_color(255,255,255,255));
            draw_aero_panel(8,64,304,90);
            draw_text("Choose what to capture",20,84,0.36f,COL_ACCENT);
            draw_text("Photo: save to SD and send to chat",20,108,0.30f,COL_TEXT);
            draw_text("Video: not supported by this build",20,128,0.28f,COL_MUTED);
            draw_aero_button(8,166,146,38,"TAKE PHOTO",attachment_selection==0?COL_GREEN:COL_ACCENT);
            draw_aero_button(166,166,146,38,"VIDEO",attachment_selection==1?COL_GREEN:COL_ACCENT);
            draw_text("A: choose   B: back",12,222,0.30f,COL_TEXT);
        } else if(attachment_browser==2) {
            char folder[52];snprintf(folder,sizeof(folder),"SD: %.40s",attachment_dir);
            draw_text(folder,10,40,0.30f,theme_color(255,255,255,255));
            for(i=0;i<6;i++){int idx=attachment_offset+i;char label[128];
                if(idx<attachment_count){snprintf(label,sizeof(label),"%s%s",attachment_entries[idx].is_dir?"[DIR] ":"",attachment_entries[idx].name);
                    draw_aero_button(8,62+i*25,304,22,label,idx==attachment_selection?COL_GREEN:COL_ACCENT);}}
            draw_text("D-pad: move  L/R: page  A: open/send  B: parent",10,222,0.27f,COL_TEXT);
        } else if(attachment_browser==3) {
            draw_text("PHOTO READY",12,40,0.39f,theme_color(255,255,255,255));
            draw_aero_panel(8,70,304,82);draw_text("captured-photo.png",18,94,0.38f,COL_TEXT);
            draw_text("Send this photo to the chat?",18,118,0.32f,COL_MUTED);
            draw_aero_button(8,174,146,38,"SEND PHOTO",COL_GREEN);
            draw_aero_button(166,174,146,38,"CANCEL",COL_RED);
        } else if(emoji_panel_open) {
            int count=picker_item_count();
            draw_aero_button(8,64,96,22,"FACES",picker_mode==0?COL_GREEN:COL_ACCENT);
            draw_aero_button(112,64,96,22,"EMOJI",picker_mode==1?COL_GREEN:COL_ACCENT);
            draw_aero_button(216,64,96,22,"STICKERS",picker_mode==2?COL_GREEN:COL_ACCENT);
            for(i=0;i<8;i++) {
                int col=i%4,row=i/4,idx=row*4+col;
                float x=8+col*78,y=94+row*34;
                char label[40];
                if(idx<count) {
                    if(picker_mode==0) {
                        static const char *faces[]={":)",":(",":D",";)","<3",":P","xD",":O"};
                        snprintf(label,sizeof(label),"%s",faces[idx]);
                    } else if(picker_mode==1) snprintf(label,sizeof(label),":%.28s:",guild_emojis[idx].name);
                    else snprintf(label,sizeof(label),"%.28s",guild_stickers[idx].name);
                    draw_aero_button(x,y,72,28,label,idx==picker_selection?COL_GREEN:COL_ACCENT);
                } else draw_aero_button(x,y,72,28,"-",theme_color(150,190,200,255));
            }
            if(count==0) draw_text(picker_mode==1?"No custom emoji":(picker_mode==2?"No stickers":"Choose a face"),12,159,0.30f,COL_MUTED);
        } else {
            draw_aero_panel(8,65,304,96);
            draw_text("Draft:",16,72,0.37f,COL_MUTED);
            draw_text(message_draft[0]?message_draft:"Your message will appear here.",16,98,0.40f,message_draft[0]?COL_TEXT:COL_MUTED);
        }
        draw_aero_button(8,174,174,38,"KEYBOARD",theme_color(74,164,194,255));
        draw_aero_button(188,174,40,38,":)",COL_ACCENT);
        draw_aero_button(232,174,80,38,"SEND",COL_GREEN);
        draw_text("Y: attach   L+Y: voice   X: emoji",10,222,0.25f,theme_color(255,255,255,255));
    }
    if(transition_active) {
        float t=(float)(osGetTime()-transition_started)/320.0f; float size,alpha;
        if(t>1.0f)t=1.0f;
        size=40.0f+280.0f*t; alpha=255.0f*(1.0f-t);
        C2D_DrawRectSolid(0,0,0.1f,320,240,theme_color(12,64,87,(u8)alpha));
        C2D_DrawRectSolid(160-size/2,120-size/2,0.0f,size,size,theme_color(58,169,205,(u8)alpha));
        if(pending_guild_index>=0&&pending_guild_index<guild_count) draw_text(guild_items[pending_guild_index].name,160-size*0.42f,112,0.44f,theme_color(255,255,255,(u8)alpha));
    }
    if(login_unzip_active) draw_unzip_overlay();
}
static void draw_login_spinner(float cx, float cy) {
    static const float dx[8]={0.0f,14.0f,20.0f,14.0f,0.0f,-14.0f,-20.0f,-14.0f};
    static const float dy[8]={-20.0f,-14.0f,0.0f,14.0f,20.0f,14.0f,0.0f,-14.0f};
    unsigned int phase=(unsigned int)(osGetTime()/85ULL)%8U;
    int i;
    for(i=0;i<8;i++) {
        unsigned int age=(unsigned int)((i+8-(int)phase)%8);
        u8 alpha=(u8)(70U+age*25U);
        float radius=(i==(int)phase)?5.0f:3.4f;
        u32 color=theme_color(55,170,207,alpha);
        C2D_DrawCircleSolid(cx+dx[i],cy+dy[i],0.0f,radius,color);
    }
}

static void draw_wrapped_message(const char *value,float x,float y,
                                  float scale,u32 color,int max_lines) {
    const int max_chars=60;
    const char *p=value?value:"";
    int line=0;

    if(max_lines<=0) return;

    while(*p && line<max_lines) {
        char part[80];
        const char *start=p;
        int n=0,last_space=-1;

        /* A newline always ends the current line; spaces are preferred
           break points when a line reaches its width limit. */
        while(*p && *p!='\n' && n<max_chars) {
            if(*p==' ') last_space=n;
            p++;
            n++;
        }

        if(*p && *p!='\n' && n==max_chars) {
            if(last_space>0) {
                n=last_space;
                p=start+n;
            } else {
                /* Never split a UTF-8 character in the middle. */
                while(n>0 && (((unsigned char)start[n]&0xC0)==0x80))
                    n--;
                p=start+n;
            }
        }

        if(n==0 && *p=='\n') {
            p++;
            line++;
            continue;
        }

        while(n>0 && start[n-1]==' ') n--;
        if(n>=(int)sizeof(part)) n=(int)sizeof(part)-1;
        memcpy(part,start,(size_t)n);
        part[n]='\0';

        if(line==max_lines-1 && p[0] && p[0]!='\n') {
            if(n>3) {
                part[n-3]='.';
                part[n-2]='.';
                part[n-1]='.';
            }
        }

        draw_text(part,x,y+(float)line*9.0f,scale,color);
        line++;

        if(*p==' ') p++;
        else if(*p=='\n') p++;
    }
}

static void render_top(void) {
    int i;
    draw_aero_background(400,240);
    if(app_state==2&&screen_state==2&&attachment_browser==5) {
        C2D_Image *preview=camera_preview_image();
        draw_aero_panel(4,4,392,232);
        if(preview) C2D_DrawImageAt(*preview,0.0f,0.0f,0.1f,NULL,1.0f,1.0f);
        else draw_text("Starting camera preview...",18,108,0.48f,COL_TEXT);
        draw_aero_panel(8,8,145,22);
        draw_text("FLUXER CAMERA",16,13,0.36f,COL_TEXT);
        draw_text("B: close camera",12,218,0.34f,COL_TEXT);
    } else if(app_state==2&&screen_state==2&&media_viewer_open) {
        float sx,sy,ox,oy;
        draw_aero_panel(8,7,384,226);
        if(media_gif.valid) {
            image_fit_dims(media_gif.width,media_gif.height,376,178,&sx,&sy,&ox,&oy);
            C2D_DrawImageAt(media_gif.image,12.0f+ox,28.0f+oy,0.1f,NULL,sx,sy);
        } else {
            image_fit_dims(media_texture.src_width,media_texture.src_height,376,178,&sx,&sy,&ox,&oy);
            C2D_DrawImageAt(media_texture.image,12.0f+ox,28.0f+oy,0.1f,NULL,sx,sy);
        }
        draw_text(media_viewer_name,16,8,0.38f,COL_ACCENT);
        draw_text(media_gif.valid?"GIF animation  |  B: back":"B: back to chat",16,220,0.34f,COL_TEXT);
    } else if(app_state==2&&screen_state==2) {
        draw_aero_panel(8,7,384,36);
        draw_text(selected_channel_name,18,12,0.62f,COL_TEXT);
        draw_text(account_name,282,18,0.34f,COL_GREEN);
        {
            int visible=3, first, j, has_media=0;
            for(j=0;j<message_count&&j<3;j++) {
                int check=message_count-1-j-list_offset;
                if(check>=0&&message_items[check].attachment_count>0) has_media=1;
            }
            /* Give media messages room to breathe: two taller message cards
               replace the cramped three-card view while attachments are visible. */
            if(has_media) visible=2;
            first=message_count>visible?message_count-visible:0;
            first-=list_offset;
            for(i=0;i<visible&&i<message_count;i++) {
                int idx=first+i;
                float y=has_media?48.0f+i*82.0f:49.0f+i*56.0f;
                float panel_h=has_media?78.0f:52.0f;
                if(idx<0||idx>=message_count) continue;
                draw_aero_panel(10,y,380,panel_h);
                draw_text(message_items[idx].author,17,y+2,0.39f,COL_ACCENT);
                draw_wrapped_message(message_items[idx].content,17,y+14,0.36f,COL_TEXT,has_media?1:4);
                if(!has_media&&(message_items[idx].embed_title[0] || message_items[idx].embed_description[0])) {
                    char embed_line[112];
                    snprintf(embed_line,sizeof(embed_line),"%.96s",
                             message_items[idx].embed_title[0]?message_items[idx].embed_title:
                             (message_items[idx].embed_provider[0]?message_items[idx].embed_provider:message_items[idx].embed_url));
                    draw_text(embed_line,17,y+36,0.29f,COL_ACCENT);
                    if(message_items[idx].embed_description[0]) {
                        char desc[104];snprintf(desc,sizeof(desc),"%.100s",message_items[idx].embed_description);
                        draw_text(desc,17,y+44,0.25f,COL_MUTED);
                    }
                }
                if(message_items[idx].attachment_count>0) {
                    int ai, limit=message_items[idx].attachment_count;
                    if(limit>4) limit=4;
                    for(ai=0;ai<limit;ai++) {
                        float ax=17.0f;
                        float ay=y+29.0f+ai*12.0f;
                        char short_name[64];
                        const char *name=message_items[idx].attachments[ai].name;
                        const char *kind=message_items[idx].attachments[ai].is_image?"IMG":
                            (message_items[idx].attachments[ai].is_video?"VID":
                            (message_items[idx].attachments[ai].is_audio?"AUD":"FILE"));
                        size_t n=strlen(name);
                        if(n>43) { memcpy(short_name,name,40); short_name[40]='~'; short_name[41]='\\0'; }
                        else snprintf(short_name,sizeof(short_name),"%s",name[0]?name:"attachment");
                        draw_aero_panel(ax,ay,366,11);
                        draw_text(short_name,ax+5,ay+1,0.29f,COL_TEXT);
                        draw_text(kind,ax+307,ay+2,0.20f,COL_MUTED);
                        draw_aero_button(ax+328,ay,35,11,"OPEN",COL_ACCENT);
                    }
                    if(message_items[idx].attachment_count>4)
                        draw_text("More attachments are available in this message.",22,y+70,0.22f,COL_MUTED);
                }
            }
        }
        draw_text(home_status,14,216,0.30f,theme_color(255,255,255,255));
        draw_text(chat_cursor_enabled?"L+R: cursor on   D-pad: move   A: select   B: close":"L+R: show cursor   Circle Pad: scroll",14,232,0.27f,theme_color(255,255,255,255));
        if(chat_cursor_enabled) {
            C2D_DrawRectSolid(chat_cursor_x-7.0f,chat_cursor_y-1.0f,0.02f,14.0f,2.0f,theme_color(255,255,255,255));
            C2D_DrawRectSolid(chat_cursor_x-1.0f,chat_cursor_y-7.0f,0.02f,2.0f,14.0f,theme_color(255,255,255,255));
            C2D_DrawRectSolid(chat_cursor_x-3.0f,chat_cursor_y-3.0f,0.01f,6.0f,6.0f,theme_color(29,93,124,255));
        }
    } else if(app_state==2) {
        draw_aero_panel(14,12,372,212);
        draw_text("FLUXER",28,25,0.86f,COL_TEXT);
        draw_text("A little place for your communities.",30,67,0.46f,COL_MUTED);
        C2D_DrawRectSolid(30,98,0.5f,340,2,theme_color(117,190,207,255));
        draw_text(account_name,30,116,0.48f,COL_GREEN);
        if(screen_state==0) { draw_text("Choose Friends to open your friend tiles,",30,155,0.42f,COL_TEXT); draw_text("or choose a community to browse its channels.",30,183,0.42f,COL_TEXT); }
        else if(screen_state==1) { draw_text("Community channels",30,155,0.48f,COL_TEXT); draw_text(home_status,30,185,0.38f,COL_MUTED); }
        else if(screen_state==3) { draw_text("Your friends",30,155,0.48f,COL_TEXT); draw_text(home_status,30,185,0.38f,COL_MUTED); }
        else { draw_text("Theme settings",30,155,0.48f,COL_TEXT); draw_text("Choose your primary and secondary colors.",30,185,0.38f,COL_MUTED); }
    } else {
        draw_aero_panel(22,14,356,210);
        draw_text("Fluxer",38,29,0.92f,COL_TEXT);
        if(app_state==4) {
            draw_text("Signing in securely",38,82,0.50f,COL_TEXT);
            draw_text("Completing the CAPTCHA check...",38,111,0.40f,COL_MUTED);
            draw_login_spinner(200.0f,174.0f);
        } else {
            draw_text("Unofficial Fluxer client for 3DS",38,75,0.40f,COL_MUTED);
            C2D_DrawRectSolid(38,112,0.5f,324,2,theme_color(117,190,207,255));
            draw_text("Sign in to your Fluxer account",38,139,0.46f,COL_TEXT);
            draw_text("Secure connection  |  HTTPS",38,172,0.38f,COL_MUTED);
        }
    }
    draw_text("*playing : title.wma",12,229,0.30f,COL_MUTED);
}

/* ---------------------------------------------------------
   MAIN
   --------------------------------------------------------- */

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    gfxInitDefault();

    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    C2D_Init(C2D_DEFAULT_MAX_OBJECTS);
    C2D_Prepare();

    /* This is a painter-ordered 2D interface. Citro2D defaults to GEQUAL
       depth testing, so decorative shadow quads at z=0.55 can occlude later
       panels and text at lower/equal depths, leaving dark blocks. Disable
       depth testing so later UI layers render over earlier ones. */
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_ALL);

    C3D_RenderTarget *top =
        C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);

    C3D_RenderTarget *bottom =
        C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);

    load_ui_theme();

    ui_font = C2D_FontLoadSystem(CFG_REGION_USA);
    text_buffer = C2D_TextBufNew(16384);

    if (!install_ca_bundle()) {
        snprintf(status_text, sizeof(status_text),
                 "Could not install HTTPS CA bundle to SD card.");
        app_state = 3;
    } else {
        Result network_rc = init_network();

        if (R_FAILED(network_rc)) {
        snprintf(status_text, sizeof(status_text),
                 "Network init failed: 0x%08lX",
                 (unsigned long)network_rc);

        app_state = 3;
        } else if (load_session_token()) {
            snprintf(status_text, sizeof(status_text), "Restoring saved Fluxer session...");
            verify_session();
            if (app_state != 2 && session_loaded_from_disk && !session_token[0])
                session_loaded_from_disk = 0;
        }
    }

    while (aptMainLoop()) {
        hidScanInput();
        if(attachment_browser==5) camera_preview_update();
        if(media_viewer_open&&media_gif.valid) gif_player_update(&media_gif,osGetTime());

        u32 down = hidKeysDown();
        u32 held = hidKeysHeld();
        circlePosition circle;
        if(media_viewer_open) {
            if(down&KEY_B)close_media_viewer();
            down=0;
            held=0;
        }
        if(app_state==2 && screen_state==2) {
            if((held&(KEY_L|KEY_R))==(KEY_L|KEY_R) && (down&(KEY_L|KEY_R))) {
                chat_cursor_enabled=!chat_cursor_enabled;
                if(chat_cursor_enabled) {
                    chat_cursor_x=200.0f;
                    chat_cursor_y=120.0f;
                    snprintf(home_status,sizeof(home_status),"Cursor enabled: D-pad move, A select, B close.");
                } else snprintf(home_status,sizeof(home_status),"Cursor hidden.");
            }
            if(chat_cursor_enabled) {
                /* Consume every navigation input while cursor mode is active.
                   This prevents the normal chat scroll handler from moving. */
                u64 now=osGetTime();
                if(now-chat_cursor_last_move>=45) {
                    if(held&KEY_LEFT) chat_cursor_x-=3.0f;
                    if(held&KEY_RIGHT) chat_cursor_x+=3.0f;
                    if(held&KEY_UP) chat_cursor_y-=3.0f;
                    if(held&KEY_DOWN) chat_cursor_y+=3.0f;
                    if(chat_cursor_x<2.0f)chat_cursor_x=2.0f;
                    if(chat_cursor_x>397.0f)chat_cursor_x=397.0f;
                    if(chat_cursor_y<2.0f)chat_cursor_y=2.0f;
                    if(chat_cursor_y>237.0f)chat_cursor_y=237.0f;
                    if(held&(KEY_LEFT|KEY_RIGHT|KEY_UP|KEY_DOWN))chat_cursor_last_move=now;
                }
                if(down&KEY_A) {
                    int has_media=0, visible=3, j;
                    for(j=0;j<message_count&&j<3;j++) {
                        int check=message_count-1-j-list_offset;
                        if(check>=0&&message_items[check].attachment_count>0) has_media=1;
                    }
                    if(has_media) visible=2;
                    int base=(message_count>visible?message_count-visible:0)-list_offset;
                    float step=has_media?82.0f:56.0f;
                    float top=has_media?48.0f:49.0f;
                    int row=(int)((chat_cursor_y-top)/step);
                    int idx=base+row;
                    float card_y=top+row*step;
                    int slot=(int)((chat_cursor_y-(card_y+29.0f))/12.0f);
                    if(has_media&&row>=0&&row<2&&idx>=0&&idx<message_count&&
                       chat_cursor_y>=card_y+29.0f&&chat_cursor_y<=card_y+77.0f&&
                       chat_cursor_x>=17.0f&&chat_cursor_x<=383.0f&&
                       slot>=0&&slot<message_items[idx].attachment_count&&slot<4)
                        open_image_attachment(idx,slot);
                    else if(!has_media) snprintf(home_status,sizeof(home_status),"No attachment cards are visible.");
                    else snprintf(home_status,sizeof(home_status),"Move the cursor onto an attachment tile, then press A.");
                }
                if(down&KEY_B) {
                    chat_cursor_enabled=0;
                    snprintf(home_status,sizeof(home_status),"Cursor hidden.");
                }
                down &= ~(KEY_A|KEY_B|KEY_UP|KEY_DOWN|KEY_LEFT|KEY_RIGHT);
            }
        } else chat_cursor_enabled=0;
        hidCircleRead(&circle);
        if(app_state==2 && screen_state==2 && !chat_cursor_enabled && !attachment_browser) {
            /* The cursor is a modal control mode: while active, neither the
               Circle Pad nor normal chat navigation may scroll the messages. */
            if(circle.dy > 60 && circle_scroll_latch != 1) {
                int max_scroll=message_count>3?message_count-3:0;
                if(list_offset<max_scroll) list_offset++;
                circle_scroll_latch=1;
            } else if(circle.dy < -60 && circle_scroll_latch != -1) {
                if(list_offset>0) list_offset--;
                circle_scroll_latch=-1;
            } else if(circle.dy > -20 && circle.dy < 20) {
                circle_scroll_latch=0;
            }
        }

        touchPosition touch;
        int touched=0,tile_touched=0,tile_index=-1;
        int composer_keyboard=0,composer_emoji=0,composer_send=0,attach_touch=0;
        int settings_touched=0,settings_primary_touch=0,settings_secondary_touch=0;
        int settings_primary_swatch=0,settings_secondary_swatch=0;
        if(down&KEY_TOUCH) {
            hidTouchRead(&touch);
            if(app_state==2&&screen_state==2&&attachment_browser&&touch.px>=8&&touch.px<=312&&touch.py>=60&&touch.py<=230)attach_touch=1;
            if(app_state==2 && !attachment_browser && touch.py>=36 && touch.py<=60 && touch.px>=230 && touch.px<=314)
                settings_touched=1;
            if(app_state==2 && !attachment_browser && screen_state==4 && touch.py>=82 && touch.py<=107 && touch.px>=14 && touch.px<=196)
                settings_primary_touch=1;
            if(app_state==2 && !attachment_browser && screen_state==4 && touch.py>=127 && touch.py<=152 && touch.px>=14 && touch.px<=196)
                settings_secondary_touch=1;
            if(app_state==2 && !attachment_browser && screen_state==4 && theme_wheel_open &&
               touch.py>=108 && touch.py<=239 && touch.px>=30 && touch.px<=162) {
                choose_theme_color(touch.px,touch.py);
            }
            touched=!attachment_browser&&touch.px>=10&&touch.px<=310&&touch.py>=185&&touch.py<=230;
            if(app_state==2&&!attachment_browser&&screen_state!=2&&touch.py>=61&&touch.py<214&&touch.px>=8&&touch.px<=312) {
                int col=touch.px<160?0:1,row=(touch.py-61)/55;
                if(row>=0&&row<3) { tile_touched=1; tile_index=list_offset+row*2+col; }
            }
            if(app_state==2&&!attachment_browser&&screen_state!=2&&touch.py>=216&&touch.py<=239&&touch.px>=264&&touch.px<=312) {
                int total=screen_state==0?guild_count+1:(screen_state==1?channel_count:friend_count);
                if(touch.px<287) { if(list_offset>=2)list_offset-=2; else list_offset=0; }
                else if(list_offset+6<total) list_offset+=2;
                selected_index=list_offset;
            }
            if(app_state==2&&screen_state==2&&!attachment_browser) {
                composer_keyboard=touch.py>=174&&touch.py<=212&&touch.px>=8&&touch.px<184;
                composer_emoji=touch.py>=174&&touch.py<=212&&touch.px>=188&&touch.px<228;
                composer_send=touch.py>=174&&touch.py<=212&&touch.px>=232&&touch.px<=312;
                if(emoji_panel_open&&touch.py>=64&&touch.py<88&&touch.px>=8&&touch.px<=312) {
                    if(touch.px<108) picker_mode=0;
                    else if(touch.px<212) picker_mode=1;
                    else picker_mode=2;
                    picker_selection=0;
                } else if(emoji_panel_open&&touch.py>=94&&touch.py<154&&touch.px>=8&&touch.px<=312) {
                    int ei=((touch.py-94)/34)*4+(touch.px-8)/78;
                    if(ei>=0&&ei<picker_item_count()) activate_picker_item(ei);
                }
            }
        }

        if (down & KEY_START)
            break;

        if (app_state == 4) {
            int solved = altcha_step(2, pending_captcha_token, sizeof(pending_captcha_token));
            if (solved == 0) {
                if ((altcha_progress() & 31UL) == 0)
                    snprintf(status_text, sizeof(status_text), "Verifying CAPTCHA... %lu attempts", altcha_progress());
            } else if (solved < 0) {
                snprintf(status_text, sizeof(status_text), "CAPTCHA could not be solved. Please try again.");
                app_state = 3;
                memset(pending_login_body, 0, sizeof(pending_login_body));
            } else {
                u32 captcha_status = 0;
                char captcha_detail[128];
                snprintf(status_text, sizeof(status_text), "Security check complete. Signing in...");
                Result captcha_rc = api_request(HTTPC_METHOD_POST, "/auth/login",
                    pending_login_body, NULL, pending_captcha_token,
                    captcha_retry_response, sizeof(captcha_retry_response),
                    &captcha_status, captcha_detail, sizeof(captcha_detail));
                memset(pending_captcha_token, 0, sizeof(pending_captcha_token));
                memset(pending_login_body, 0, sizeof(pending_login_body));
                if (R_FAILED(captcha_rc)) {
                    snprintf(status_text, sizeof(status_text), "CAPTCHA retry failed: %.90s", captcha_detail);
                    app_state = 3;
                } else if (captcha_status != 200) {
                    show_api_error(captcha_status, captcha_retry_response);
                } else {
                    int auth_result = accept_auth_response(captcha_retry_response);
                    if (auth_result == 1) verify_session();
                    else if (auth_result != 2) {
                        snprintf(status_text, sizeof(status_text), "Unexpected response after CAPTCHA.");
                        app_state = 3;
                    }
                }
            }
        }

        if ((app_state == 0 || app_state == 3) &&
            ((down & KEY_A) || touched)) {

            submit_password_login();
        }
        else if (app_state == 1 &&
                 ((down & KEY_A) || touched)) {

            submit_mfa_code();
        }
        else if(app_state==2) {
            int total=screen_state==0?guild_count+1:(screen_state==1?channel_count:(screen_state==3?friend_count:message_count));
            if(attachment_browser) {
                if(attachment_browser==1) {
                    if(down&KEY_UP){if(attachment_selection>0)attachment_selection--;}
                    else if(down&KEY_DOWN){if(attachment_selection<2)attachment_selection++;}
                    else if((down&KEY_A)||attach_touch) {
                        int choice=attachment_selection;
                        if(attach_touch){if(touch.py>=70&&touch.py<110)choice=0;else if(touch.py>=116&&touch.py<156)choice=1;else if(touch.py>=174)choice=2;}
                        if(choice==0){attachment_selection=0;if(camera_preview_start())attachment_browser=5;else{attachment_browser=1;snprintf(home_status,sizeof(home_status),"Camera preview could not start.");}}
                        else if(choice==1){snprintf(attachment_dir,sizeof(attachment_dir),"sdmc:/");refresh_attachment_entries();attachment_browser=2;}
                        else attachment_browser=0;
                    } else if(down&KEY_B)attachment_browser=0;
                } else if(attachment_browser==5) {
                    int choose=-1;
                    if(down&KEY_B) {
                        camera_preview_stop();
                        attachment_browser=1;
                        attachment_selection=0;
                    } else if(down&(KEY_UP|KEY_DOWN)) {
                        attachment_selection=attachment_selection?0:1;
                    } else if(attach_touch) {
                        if(touch.py>=154&&touch.py<194) choose=touch.px<160?0:1;
                        else if(touch.py>=202) choose=2;
                    } else if(down&KEY_A) choose=attachment_selection;
                    if(choose==2) {
                        camera_preview_stop();
                        attachment_browser=1;
                    } else if(choose==0) {
                        camera_preview_stop();
                        snprintf(home_status,sizeof(home_status),"Capturing and saving photo...");
                        if(capture_photo_to_png()) {
                            struct stat photo_stat;
                            if(stat(captured_photo_path,&photo_stat)==0 && S_ISREG(photo_stat.st_mode) && photo_stat.st_size>0) {
                                snprintf(home_status,sizeof(home_status),"Uploading saved photo...");
                                upload_attachment_path(captured_photo_path);
                                if(strncmp(home_status,"File sent successfully.",23)==0) attachment_browser=0;
                                else attachment_browser=3;
                            } else {snprintf(home_status,sizeof(home_status),"Photo save failed: file missing.");attachment_browser=1;}
                        } else attachment_browser=1;
                    } else if(choose==1) {
                        snprintf(home_status,sizeof(home_status),"Video capture is not implemented yet.");
                    }
                } else if(attachment_browser==4) {
                    if(down&KEY_B) {attachment_browser=1;attachment_selection=0;}
                    else if(down&KEY_A) {attachment_browser=5;attachment_selection=0;}
                } else if(attachment_browser==2) {
                    if(down&KEY_B){
                        size_t n=strlen(attachment_dir);
                        if(n>6){
                            char *slash=strrchr(attachment_dir,'/');
                            if(slash && slash>attachment_dir+5){
                                if(slash==attachment_dir+6)attachment_dir[7]='\\0';
                                else *slash='\\0';
                                refresh_attachment_entries();
                            } else attachment_browser=1;
                        } else attachment_browser=1;
                    } else if((down&KEY_L)||(down&KEY_R)) {
                        if(down&KEY_L) attachment_selection-=6;
                        else attachment_selection+=6;
                        if(attachment_selection<0) attachment_selection=0;
                        if(attachment_selection>=attachment_count) attachment_selection=attachment_count?attachment_count-1:0;
                        attachment_offset=(attachment_selection/6)*6;
                    } else if(((down&KEY_UP)||(held&KEY_UP)) && osGetTime()-attachment_last_move>=160){if(attachment_selection>0)attachment_selection--;if(attachment_selection<attachment_offset)attachment_offset=attachment_selection;attachment_last_move=osGetTime();}
                    else if(((down&KEY_DOWN)||(held&KEY_DOWN)) && osGetTime()-attachment_last_move>=160){if(attachment_selection+1<attachment_count)attachment_selection++;if(attachment_selection>=attachment_offset+6)attachment_offset=attachment_selection-5;attachment_last_move=osGetTime();}
                    else if((down&KEY_A)||attach_touch){
                        int idx=attachment_selection;
                        if(attach_touch){idx=attachment_offset+(touch.py-62)/25;if(idx>=attachment_offset+6)idx=attachment_offset+5;}
                        if(idx>=0&&idx<attachment_count){
                            AttachmentEntry *e=&attachment_entries[idx];char chosen[512];
                            snprintf(chosen,sizeof(chosen),"%s%s%s",attachment_dir,attachment_dir[strlen(attachment_dir)-1]=='/'?"":"/",e->name);
                            if(e->is_dir){snprintf(attachment_dir,sizeof(attachment_dir),"%s/",chosen);refresh_attachment_entries();}
                            else{upload_attachment_path(chosen);attachment_browser=0;attachment_selection=0;attachment_offset=0;}
                        }
                    }
                } else if(attachment_browser==3) {
                    if((down&KEY_A)||(attach_touch&&touch.py>=174&&touch.px<160)){
                        struct stat photo_stat;
                        if(stat(captured_photo_path,&photo_stat)==0 && S_ISREG(photo_stat.st_mode) && photo_stat.st_size>0) {
                            upload_attachment_path(captured_photo_path);
                            if(strncmp(home_status,"File sent successfully.",23)==0) attachment_browser=0;
                        } else snprintf(home_status,sizeof(home_status),"Saved photo missing from SD card.");
                    } else if((down&KEY_B)||(attach_touch&&touch.py>=174))attachment_browser=0;
                }
            } else if(settings_touched) {
                if(screen_state==4) { screen_state=settings_return_screen; theme_wheel_open=0; }
                else { settings_return_screen=screen_state; screen_state=4; selected_index=0; }
            } else if(screen_state==4) {
                if(settings_primary_swatch) {
                    theme_edit_target=0; theme_wheel_open=1; selected_index=0;
                } else if(settings_secondary_swatch) {
                    theme_edit_target=1; theme_wheel_open=1; selected_index=1;
                } else if(settings_primary_touch || ((down&KEY_A)&&selected_index==0)) {
                    theme_edit_target=0; theme_wheel_open=1; selected_index=0;
                } else if(settings_secondary_touch || ((down&KEY_A)&&selected_index==1)) {
                    theme_edit_target=1; theme_wheel_open=1; selected_index=1;
                } else if(down&KEY_B) { if(theme_wheel_open) theme_wheel_open=0; else screen_state=settings_return_screen; }
                else if(down&KEY_UP) { selected_index=(selected_index+1)%2; }
                else if(down&KEY_DOWN) { selected_index=(selected_index+1)%2; }
            } else if(down&KEY_X) {
                if(screen_state==2) { emoji_panel_open=!emoji_panel_open; picker_mode=0; picker_selection=0; }
                else {
                    delete_saved_session(); memset(session_token,0,sizeof(session_token)); memset(account_name,0,sizeof(account_name));
                    snprintf(account_name,sizeof(account_name),"Not signed in");
                    dm_count=guild_count=channel_count=message_count=friend_count=0;
                    screen_state=0; selected_index=0; list_offset=0; app_state=0;
                    snprintf(status_text,sizeof(status_text),"Logged out. Saved session deleted.");
                }
            } else if(screen_state==2&&emoji_panel_open&&(down&(KEY_LEFT|KEY_RIGHT|KEY_UP|KEY_DOWN))) {
                int count=picker_item_count();
                if(count>0) {
                    if(down&KEY_LEFT) { if(picker_selection>0) picker_selection--; }
                    else if(down&KEY_RIGHT) { if(picker_selection<count-1) picker_selection++; }
                    else if(down&KEY_UP) { if(picker_selection>=4) picker_selection-=4; }
                    else if(down&KEY_DOWN) { if(picker_selection+4<count) picker_selection+=4; }
                }
            } else if(screen_state==2&&emoji_panel_open&&(down&KEY_A)) activate_picker_item(picker_selection);
            else if(screen_state==2&&composer_keyboard) open_message_keyboard();
            else if(screen_state==2&&composer_emoji) { emoji_panel_open=!emoji_panel_open; picker_mode=0; picker_selection=0; }
            else if(screen_state==2&&composer_send) send_chat_message();
            else if(screen_state==2&&(down&KEY_Y)) {
                if(held&KEY_L) {
                    int item_count=active_is_dm?dm_count:channel_count;
                    if(active_channel>=0&&active_channel<item_count) {
                        ChatItem *item=active_is_dm?&dm_items[active_channel]:&channel_items[active_channel];
                        voice_message_record_and_send(item->id,session_token,home_status,sizeof(home_status));
                        load_messages(item->id,item->name,active_is_dm,active_channel);
                    } else snprintf(home_status,sizeof(home_status),"Open a chat before recording.");
                } else {
                    open_attachment_menu();
                    attachment_selection=0;
                    attachment_offset=0;
                }
            }
            else if(screen_state==2&&(down&KEY_A)) send_chat_message();
            else if(down&KEY_B) {
                if(screen_state==2) { screen_state=chat_return_screen; selected_index=chat_return_selection; list_offset=(selected_index/6)*6; emoji_panel_open=0; }
                else if(screen_state==1||screen_state==3) { screen_state=0; selected_index=0; list_offset=0; }
            } else if(screen_state!=2&&(down&KEY_RIGHT)) { if(total>0&&selected_index<total-1)selected_index++; }
            else if(screen_state!=2&&(down&KEY_LEFT)) { if(selected_index>0)selected_index--; }
            else if(screen_state!=2&&(down&KEY_DOWN)) { if(selected_index+2<total)selected_index+=2; else if(selected_index<total-1)selected_index=total-1; }
            else if(screen_state!=2&&(down&KEY_UP)) { if(selected_index>=2)selected_index-=2; else selected_index=0; }
            if(screen_state!=2) {
                /* Scroll one row at a time and keep the highlighted tile visible. */
                if(selected_index<list_offset) list_offset=(selected_index/2)*2;
                if(selected_index>=list_offset+6) list_offset=((selected_index/2)-2)*2;
                if(list_offset<0) list_offset=0;
                if(tile_touched&&tile_index>=0&&tile_index<total)selected_index=tile_index;
                if((down&KEY_A)||tile_touched) {
                    if(screen_state==0) {
                        if(selected_index==0) { screen_state=3; selected_index=0; list_offset=0; snprintf(home_status,sizeof(home_status),"%d friends",friend_count); }
                        else { pending_guild_index=selected_index-1; transition_active=1; transition_started=osGetTime(); }
                    } else if(screen_state==1&&selected_index<channel_count) {
                        int type=channel_items[selected_index].type;
                        if(type==4)snprintf(home_status,sizeof(home_status),"Category tile: channels are listed in this community.");
                        else if(type==15||type==16)snprintf(home_status,sizeof(home_status),"Forum/media posts are not supported yet.");
                        else if(type==998)snprintf(home_status,sizeof(home_status),"This channel links to an external destination.");
                        else load_messages(channel_items[selected_index].id,channel_items[selected_index].name,0,selected_index);
                    } else if(screen_state==3&&selected_index<friend_count) {
                        int di=friend_items[selected_index].dm_index;
                        if(di>=0) {
                            load_messages(dm_items[di].id,friend_items[selected_index].name,1,di);
                        } else {
                            char create_body[96],create_detail[128];
                            static char create_response[HTTP_BODY_MAX];
                            u32 create_code=0;
                            snprintf(create_body,sizeof(create_body),"{\"recipient_id\":\"%s\"}",friend_items[selected_index].id);
                            Result create_rc=api_request(HTTPC_METHOD_POST,"/users/@me/channels",create_body,session_token,NULL,create_response,sizeof(create_response),&create_code,create_detail,sizeof(create_detail));
                            if(R_FAILED(create_rc)||(create_code!=200&&create_code!=201)) {
                                snprintf(home_status,sizeof(home_status),"Open DM failed: HTTP %lu %.65s",(unsigned long)create_code,create_detail);
                            } else {
                                char new_channel_id[32];
                                if(json_string(create_response,"id",new_channel_id,sizeof(new_channel_id))) {
                                    int new_index;
                                    if(dm_count<MAX_ITEMS) {
                                        new_index=dm_count++;
                                        memset(&dm_items[new_index],0,sizeof(dm_items[new_index]));
                                        snprintf(dm_items[new_index].id,sizeof(dm_items[new_index].id),"%s",new_channel_id);
                                        snprintf(dm_items[new_index].name,sizeof(dm_items[new_index].name),"%s",friend_items[selected_index].name);
                                        snprintf(dm_items[new_index].peer_id,sizeof(dm_items[new_index].peer_id),"%s",friend_items[selected_index].id);
                                    } else new_index=0;
                                    friend_items[selected_index].dm_index=new_index;
                                    load_messages(new_channel_id,friend_items[selected_index].name,1,new_index);
                                } else snprintf(home_status,sizeof(home_status),"DM opened, but channel ID was missing.");
                            }
                        }
                    }
                }
            } else if(message_count>0) {
                int max_scroll=message_count>3?message_count-3:0;
                /* Newest messages sit at the bottom: Up reveals older history,
                   Down returns toward the newest messages. */
                if(down&KEY_UP) { if(list_offset<max_scroll)list_offset++; }
                else if(down&KEY_DOWN) { if(list_offset>0)list_offset--; }
                selected_index=list_offset;
            }
        }
        if(transition_active&&(osGetTime()-transition_started)>=320) {
            int gi=pending_guild_index; transition_active=0; pending_guild_index=-1;
            if(gi>=0&&gi<guild_count)load_guild_channels(gi);
        }
        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);

        C2D_TextBufClear(text_buffer);

        C2D_TargetClear(top, COL_BG);
        C2D_SceneBegin(top);
        render_top();

        C2D_TargetClear(bottom, COL_BG);
        C2D_SceneBegin(bottom);
        render_bottom();

        C3D_FrameEnd(0);
    }

    if(media_texture.valid)image_texture_free(&media_texture);
    memset(session_token, 0, sizeof(session_token));
    memset(mfa_ticket, 0, sizeof(mfa_ticket));

    cleanup_network();

    C2D_TextBufDelete(text_buffer);
    C2D_FontFree(ui_font);

    C2D_Fini();
    C3D_Fini();
    gfxExit();

    return 0;
}
