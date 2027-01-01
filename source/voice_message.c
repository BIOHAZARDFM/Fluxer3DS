#include <3ds.h>
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "voice_message.h"

#define VOICE_RATE 16360
#define VOICE_SECONDS 6
#define VOICE_SAMPLES (VOICE_RATE * VOICE_SECONDS)
#define VOICE_BYTES (VOICE_SAMPLES * 2)
#define MIC_SHARED_SIZE 0x100000

static void put_u16(FILE *f, unsigned int v)
{
    fputc((int)(v & 255), f);
    fputc((int)((v >> 8) & 255), f);
}

static void put_u32(FILE *f, unsigned int v)
{
    put_u16(f, v & 65535);
    put_u16(f, v >> 16);
}

static int write_wave(const char *path, const s16 *samples, unsigned int bytes)
{
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    fwrite("RIFF", 1, 4, f);
    put_u32(f, 36 + bytes);
    fwrite("WAVEfmt ", 1, 8, f);
    put_u32(f, 16);
    put_u16(f, 1);
    put_u16(f, 1);
    put_u32(f, VOICE_RATE);
    put_u32(f, VOICE_RATE * 2);
    put_u16(f, 2);
    put_u16(f, 16);
    fwrite("data", 1, 4, f);
    put_u32(f, bytes);
    if (fwrite(samples, 1, bytes, f) != bytes) {
        fclose(f);
        remove(path);
        return 0;
    }
    return fclose(f) == 0;
}

static void make_waveform(const s16 *samples, char *out, size_t cap)
{
    static const char table[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    unsigned char raw[64];
    size_t i, used = 0;
    for (i = 0; i < sizeof(raw); i++) {
        size_t first = (VOICE_SAMPLES * i) / sizeof(raw);
        size_t last = (VOICE_SAMPLES * (i + 1)) / sizeof(raw);
        unsigned int peak = 0;
        size_t j;
        for (j = first; j < last; j++) {
            int v = samples[j];
            unsigned int a = (unsigned int)(v < 0 ? -v : v);
            if (a > peak) peak = a;
        }
        raw[i] = (unsigned char)((peak * 255U) / 32768U);
    }
    for (i = 0; i < sizeof(raw); i += 3) {
        unsigned int a = raw[i];
        unsigned int b = i + 1 < sizeof(raw) ? raw[i + 1] : 0;
        unsigned int c = i + 2 < sizeof(raw) ? raw[i + 2] : 0;
        if (used + 4 >= cap) break;
        out[used++] = table[a >> 2];
        out[used++] = table[((a & 3) << 4) | (b >> 4)];
        out[used++] = i + 1 < sizeof(raw) ? table[((b & 15) << 2) | (c >> 6)] : '=';
        out[used++] = i + 2 < sizeof(raw) ? table[c & 63] : '=';
    }
    out[used] = '\0';
}

static size_t discard_response(char *ptr, size_t size, size_t count, void *ctx)
{
    (void)ptr;
    (void)ctx;
    if (size && count > (size_t)-1 / size) return 0;
    return size * count;
}

static int upload_voice(const char *channel_id, const char *token,
                        const char *path, const char *waveform,
                        char *status, size_t status_size)
{
    CURL *easy = NULL;
    curl_mime *mime = NULL;
    curl_mimepart *part;
    struct curl_slist *headers = NULL;
    char url[512], auth[2080], meta[512];
    long http = 0;
    CURLcode cc;
    int ok = 0;

    snprintf(url, sizeof(url), "https://api.fluxer.app/v1/channels/%s/messages", channel_id);
    snprintf(auth, sizeof(auth), "Authorization: Bearer %s", token);
    snprintf(meta, sizeof(meta),
        "{\"content\":\"\",\"flags\":8192,\"attachments\":[{"
        "\"id\":\"0\",\"filename\":\"voice-message.wav\","
        "\"content_type\":\"audio/wav\",\"duration_secs\":%d,"
        "\"waveform\":\"%s\"}]}", VOICE_SECONDS, waveform);

    easy = curl_easy_init();
    if (!easy) goto done;
    headers = curl_slist_append(headers, "Accept: application/json");
    headers = curl_slist_append(headers, auth);
    mime = curl_mime_init(easy);
    if (!headers || !mime) goto done;

    part = curl_mime_addpart(mime);
    if (!part || curl_mime_name(part, "payload_json") ||
        curl_mime_data(part, meta, CURL_ZERO_TERMINATED)) goto done;
    part = curl_mime_addpart(mime);
    if (!part || curl_mime_name(part, "files[0]") ||
        curl_mime_filedata(part, path) ||
        curl_mime_type(part, "audio/wav")) goto done;

    curl_easy_setopt(easy, CURLOPT_URL, url);
    curl_easy_setopt(easy, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(easy, CURLOPT_MIMEPOST, mime);
    curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, discard_response);
    curl_easy_setopt(easy, CURLOPT_USERAGENT, "Fluxer3DS/0.4");
    curl_easy_setopt(easy, CURLOPT_CAINFO, "sdmc:/3ds/Fluxer3DS/data/ssl/cacert.pem");
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, 25L);
    curl_easy_setopt(easy, CURLOPT_TIMEOUT, 120L);
    curl_easy_setopt(easy, CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_2);
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 2L);
    cc = curl_easy_perform(easy);
    if (cc != CURLE_OK) {
        snprintf(status, status_size, "Voice upload failed: %.70s", curl_easy_strerror(cc));
        goto done;
    }
    curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &http);
    if (http == 200 || http == 201 || http == 204) {
        snprintf(status, status_size, "Voice message sent.");
        ok = 1;
    } else {
        snprintf(status, status_size, "Voice upload rejected: HTTP %ld", http);
    }

done:
    if (!ok && status[0] == '\0')
        snprintf(status, status_size, "Could not prepare voice upload.");
    if (mime) curl_mime_free(mime);
    if (headers) curl_slist_free_all(headers);
    if (easy) curl_easy_cleanup(easy);
    return ok;
}

int voice_message_record_and_send(const char *channel_id,
                                  const char *session_token,
                                  char *status, size_t status_size)
{
    u8 *shared = NULL;
    const char *path = "sdmc:/3ds/Fluxer3DS/voice-message.wav";
    char waveform[128];
    bool sampling = false;
    Result rc;
    int mic_started = 0, mic_ready = 0, ok = 0;
    u32 data_size = VOICE_BYTES;

    if (!channel_id || !channel_id[0] || !session_token || !session_token[0]) {
        snprintf(status, status_size, "Open a chat before recording.");
        return 0;
    }
    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/3ds/Fluxer3DS", 0777);
    shared = (u8 *)linearAlloc(MIC_SHARED_SIZE);
    if (!shared) {
        snprintf(status, status_size, "Not enough memory for microphone.");
        return 0;
    }
    memset(shared, 0, MIC_SHARED_SIZE);
    rc = micInit(shared, MIC_SHARED_SIZE);
    if (R_FAILED(rc)) {
        snprintf(status, status_size, "Microphone init failed: %08lX", (unsigned long)rc);
        goto done;
    }
    mic_ready = 1;
    MICU_SetPower(true);
    MICU_SetGain(0x60);
    snprintf(status, status_size, "Recording voice message (6 seconds)...");
    rc = MICU_StartSampling(MICU_ENCODING_PCM16_SIGNED,
                            MICU_SAMPLE_RATE_16360, 0, data_size, false);
    if (R_FAILED(rc)) {
        snprintf(status, status_size, "Microphone start failed: %08lX", (unsigned long)rc);
        goto done;
    }
    mic_started = 1;
    do {
        svcSleepThread(10000000LL);
        rc = MICU_IsSampling(&sampling);
        if (R_FAILED(rc)) {
            snprintf(status, status_size, "Microphone read failed: %08lX", (unsigned long)rc);
            goto done;
        }
    } while (sampling);
    MICU_StopSampling();
    mic_started = 0;

    if (!write_wave(path, (const s16 *)shared, data_size)) {
        snprintf(status, status_size, "Could not save voice recording.");
        goto done;
    }
    make_waveform((const s16 *)shared, waveform, sizeof(waveform));
    snprintf(status, status_size, "Uploading voice message...");
    ok = upload_voice(channel_id, session_token, path, waveform, status, status_size);
    remove(path);

done:
    if (mic_started) MICU_StopSampling();
    if (mic_ready) {
        MICU_SetPower(false);
        micExit();
    }
    if (shared) linearFree(shared);
    return ok;
}
