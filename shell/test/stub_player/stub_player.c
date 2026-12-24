// SPDX-License-Identifier: GPL-2.0-or-later
//
// A stand-in libmoonfin_aml.so built from player/include/moonfin_aml.h, so the shell plugin can be tested on the
// box before the real player exists. It plays nothing and changes nothing on the box: it checks the DRM fd
// it is given (read-only), records every call, and emits the event shapes the header documents from its own event
// thread, including subtitle_bitmap with a real maml_rgba_buffer every 2 s while "playing".
//
// STUB_LOG=<path>  JSON-lines log of every call (default: stderr only)
// STUB_LOG_ARGS=1  also log open's url, headers and options text in full (unit tests only: headers carry tokens)
//
// Unlike the real player, the stub emits the events of open, pause, seek and stop from the calling thread, before the
// call returns; position and subtitle_bitmap come from its own event thread, as in the real player.

#include "moonfin_aml.h"

#include <errno.h>
#include <stdbool.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <xf86drm.h>
#include <xf86drmMode.h>

struct maml_player {
    int drm_fd;
    maml_event_cb cb;
    void *user;
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    bool quit;
    char state[16];
    int64_t position_ms;
    int64_t duration_ms;
    double speed;
    int audio_delay_ms;
    int audio, subtitle;
    int rect[4];
    int open_count;
    char url[256];
    bool bitmap_shown;
};

static FILE *stub_log;
static long stub_frees;  // maml_free calls, reported by maml_get_state_json as "frees"
static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;

static void logf_json(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    pthread_mutex_lock(&log_lock);
    if (stub_log == NULL) {
        const char *path = getenv("STUB_LOG");
        if (path != NULL && *path) stub_log = fopen(path, "a");
    }
    fprintf(stderr, "[stub_player] %s\n", buf);
    if (stub_log != NULL) {
        fprintf(stub_log, "{\"wall\":%.3f,%s\n", ts.tv_sec + ts.tv_nsec / 1e9, buf + 1);
        fflush(stub_log);
    }
    pthread_mutex_unlock(&log_lock);
}

// JSON string body of s (no quotes) into out, truncated to fit.
static void json_esc(char *out, size_t size, const char *s) {
    size_t o = 0;
    for (; s != NULL && *s && o + 7 < size; s++) {
        unsigned char c = (unsigned char) *s;
        if (c == '"' || c == '\\') {
            out[o++] = '\\';
            out[o++] = (char) c;
        } else if (c < 0x20) {
            o += (size_t) snprintf(out + o, size - o, "\\u%04x", c);
        } else {
            out[o++] = (char) c;
        }
    }
    out[o] = 0;
}

static void emitf(maml_player *p, const char *fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    p->cb(p->user, buf);
}

// A subtitle-like bitmap: a translucent dark blue box with a white bar that moves with the frame number, straight alpha.
static maml_rgba_buffer *make_bitmap(int w, int h, int n) {
    maml_rgba_buffer *b = malloc(sizeof *b + (size_t) w * h * 4);
    if (b == NULL) return NULL;
    b->width = w;
    b->height = h;
    b->stride = w * 4;
    b->reserved = 0;
    int bar = (n * 37) % (w - 40);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint8_t *px = b->data + (size_t) y * b->stride + (size_t) x * 4;
            bool border = x < 4 || y < 4 || x >= w - 4 || y >= h - 4;
            bool white = (x >= bar && x < bar + 40 && y >= 12 && y < h - 12);
            if (border) { px[0] = 255; px[1] = 210; px[2] = 0; px[3] = 255; }       // yellow frame, opaque
            else if (white) { px[0] = 255; px[1] = 255; px[2] = 255; px[3] = 255; }
            else { px[0] = 32; px[1] = 64; px[2] = 128; px[3] = 128; }             // dark blue at 50 %, straight
                                                                                     // alpha: the plugin premultiplies
                                                                                     // it to 16, 32, 64, 128
        }
    }
    return b;
}

static void *event_thread(void *arg) {
    maml_player *p = arg;
    int tick = 0;
    pthread_mutex_lock(&p->lock);
    while (!p->quit) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 250 * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        pthread_cond_timedwait(&p->cond, &p->lock, &ts);
        if (p->quit) break;
        if (strcmp(p->state, "playing") != 0) continue;
        p->position_ms += (int64_t) (250 * p->speed);
        if (p->duration_ms > 0 && p->position_ms >= p->duration_ms) {
            p->position_ms = p->duration_ms;
            snprintf(p->state, sizeof p->state, "ended");
            pthread_mutex_unlock(&p->lock);
            emitf(p, "{\"type\":\"state\",\"state\":\"ended\",\"reason\":\"eof\"}");
            pthread_mutex_lock(&p->lock);
            continue;
        }
        int64_t pos = p->position_ms;
        bool subs = p->subtitle >= 0;
        tick++;
        pthread_mutex_unlock(&p->lock);
        emitf(p, "{\"type\":\"position\",\"ms\":%" PRId64 ",\"buffered_ms\":%" PRId64 "}", pos, pos + 8000);
        if (subs && tick % 8 == 0) {
            int n = tick / 8;
            maml_rgba_buffer *b = make_bitmap(640, 96, n);
            emitf(p,
                  "{\"type\":\"subtitle_bitmap\",\"stream\":3,\"start_ms\":%" PRId64 ",\"end_ms\":%" PRId64
                  ",\"x\":640,\"y\":900,\"width\":640,\"height\":96,\"canvas_width\":1920,\"canvas_height\":1080,"
                  "\"buffer\":%" PRIuPTR "}",
                  pos, pos + 1900, (uintptr_t) b);
            logf_json("{\"ev\":\"subtitle_bitmap\",\"n\":%d,\"buffer\":%" PRIuPTR "}", n, (uintptr_t) b);
        }
        pthread_mutex_lock(&p->lock);
    }
    pthread_mutex_unlock(&p->lock);
    return NULL;
}

maml_player *maml_create(int drm_fd, maml_event_cb cb, void *user) {
    maml_player *p = calloc(1, sizeof *p);
    if (p == NULL || cb == NULL) {
        free(p);
        return NULL;
    }
    p->drm_fd = drm_fd;
    p->cb = cb;
    p->user = user;
    p->speed = 1.0;
    p->subtitle = -1;
    p->audio = -1;
    snprintf(p->state, sizeof p->state, "idle");
    pthread_mutex_init(&p->lock, NULL);
    pthread_cond_init(&p->cond, NULL);

    // Read-only checks of the fd: is it DRM master, can it read the CRTC and its properties (what the real player
    // writes Dolby Vision controls to).
    int master = drm_fd >= 0 ? drmIsMaster(drm_fd) : 0;
    int crtc_w = 0, crtc_h = 0, crtc_hz = 0, n_props = 0;
    char dv_enable[32] = "absent";
    drmModeRes *res = drm_fd >= 0 ? drmModeGetResources(drm_fd) : NULL;
    if (res != NULL) {
        for (int i = 0; i < res->count_crtcs; i++) {
            drmModeCrtc *c = drmModeGetCrtc(drm_fd, res->crtcs[i]);
            if (c != NULL && c->mode_valid) {
                crtc_w = c->mode.hdisplay;
                crtc_h = c->mode.vdisplay;
                crtc_hz = c->mode.vrefresh;
                drmModeObjectProperties *props = drmModeObjectGetProperties(drm_fd, c->crtc_id, DRM_MODE_OBJECT_CRTC);
                if (props != NULL) {
                    n_props = props->count_props;
                    for (uint32_t k = 0; k < props->count_props; k++) {
                        drmModePropertyRes *pr = drmModeGetProperty(drm_fd, props->props[k]);
                        if (pr != NULL) {
                            if (strcmp(pr->name, "dv_enable") == 0) {
                                snprintf(dv_enable, sizeof dv_enable, "%" PRIu64, props->prop_values[k]);
                            }
                            drmModeFreeProperty(pr);
                        }
                    }
                    drmModeFreeObjectProperties(props);
                }
            }
            if (c != NULL) drmModeFreeCrtc(c);
            if (crtc_w) break;
        }
        drmModeFreeResources(res);
    }
    logf_json("{\"ev\":\"create\",\"drm_fd\":%d,\"is_master\":%d,\"crtc_mode\":\"%dx%d@%d\",\"crtc_props\":%d,"
              "\"dv_enable\":\"%s\"}",
              drm_fd, master, crtc_w, crtc_h, crtc_hz, n_props, dv_enable);
    pthread_create(&p->thread, NULL, event_thread, p);
    return p;
}

static void set_state(maml_player *p, const char *s) {
    pthread_mutex_lock(&p->lock);
    snprintf(p->state, sizeof p->state, "%s", s);
    pthread_cond_signal(&p->cond);
    pthread_mutex_unlock(&p->lock);
    emitf(p, "{\"type\":\"state\",\"state\":\"%s\"}", s);
}

int maml_open(maml_player *p, const char *url, const char *headers_json, int64_t start_ms, const char *options_json) {
    if (p == NULL || url == NULL) return MAML_ERR_INVALID;
    // Log the call with the headers' keys only (values may be tokens).
    logf_json("{\"ev\":\"open\",\"url_len\":%zu,\"has_headers\":%s,\"start_ms\":%" PRId64 ",\"options_len\":%zu}",
              strlen(url), headers_json != NULL ? "true" : "false", start_ms,
              options_json != NULL ? strlen(options_json) : (size_t) 0);
    const char *log_args = getenv("STUB_LOG_ARGS");
    if (log_args != NULL && strcmp(log_args, "1") == 0) {
        char u[256], h[256], o[256];
        json_esc(u, sizeof u, url);
        json_esc(h, sizeof h, headers_json != NULL ? headers_json : "(null)");
        json_esc(o, sizeof o, options_json != NULL ? options_json : "(null)");
        logf_json("{\"ev\":\"open_args\",\"url\":\"%s\",\"headers\":\"%s\",\"options\":\"%s\"}", u, h, o);
    }
    pthread_mutex_lock(&p->lock);
    snprintf(p->url, sizeof p->url, "%s", url);
    p->position_ms = start_ms;
    p->duration_ms = 600000;
    p->open_count++;
    if (options_json != NULL && strstr(options_json, "\"subtitle\"") != NULL) {
        const char *s = strstr(options_json, "\"subtitle\"");
        s = strchr(s, ':');
        if (s != NULL) p->subtitle = atoi(s + 1);
    }
    pthread_mutex_unlock(&p->lock);
    set_state(p, "opening");
    emitf(p, "{\"type\":\"duration\",\"ms\":600000}");
    emitf(p,
          "{\"type\":\"tracks\",\"video\":[{\"index\":0,\"codec\":\"hevc\",\"width\":3840,\"height\":2160}],"
          "\"audio\":[{\"index\":1,\"codec\":\"truehd\",\"language\":\"eng\",\"title\":\"TrueHD Atmos 7.1\","
          "\"channels\":8,\"default\":true}],\"subtitle\":[{\"index\":3,\"codec\":\"hdmv_pgs_subtitle\","
          "\"language\":\"eng\",\"bitmap\":true}],\"selected\":{\"video\":0,\"audio\":1,\"subtitle\":%d}}",
          p->subtitle);
    emitf(p,
          "{\"type\":\"video\",\"stream\":0,\"codec\":\"hevc\",\"profile\":\"Main 10\",\"width\":3840,\"height\":2160,"
          "\"bit_depth\":10,\"frame_rate\":23.976,\"frame_rate_num\":24000,\"frame_rate_den\":1001,\"dv_profile\":7,"
          "\"el_present\":true,\"fel\":true,\"fel_source\":\"config\",\"hdr_type\":\"dolby_vision\"}");
    set_state(p, "buffering");
    set_state(p, "playing");
    return MAML_OK;
}

int maml_play(maml_player *p) {
    if (p == NULL) return MAML_ERR_INVALID;
    logf_json("{\"ev\":\"play\"}");
    set_state(p, "playing");
    return MAML_OK;
}

int maml_pause(maml_player *p) {
    if (p == NULL) return MAML_ERR_INVALID;
    logf_json("{\"ev\":\"pause\"}");
    set_state(p, "paused");
    emitf(p, "{\"type\":\"position\",\"ms\":%" PRId64 ",\"buffered_ms\":%" PRId64 "}", p->position_ms, p->position_ms);
    return MAML_OK;
}

int maml_seek(maml_player *p, int64_t ms) {
    if (p == NULL || ms < 0) return MAML_ERR_INVALID;
    logf_json("{\"ev\":\"seek\",\"ms\":%" PRId64 "}", ms);
    pthread_mutex_lock(&p->lock);
    p->position_ms = ms;
    pthread_mutex_unlock(&p->lock);
    emitf(p, "{\"type\":\"position\",\"ms\":%" PRId64 ",\"buffered_ms\":%" PRId64 "}", ms, ms);
    return MAML_OK;
}

int maml_stop(maml_player *p) {
    if (p == NULL) return MAML_ERR_INVALID;
    logf_json("{\"ev\":\"stop\"}");
    pthread_mutex_lock(&p->lock);
    bool was_open = strcmp(p->state, "idle") != 0;
    snprintf(p->state, sizeof p->state, "idle");
    pthread_mutex_unlock(&p->lock);
    if (was_open) {
        // clears the bitmap shown, as the header documents (width 0, buffer 0)
        emitf(p, "{\"type\":\"subtitle_bitmap\",\"stream\":3,\"start_ms\":-1,\"end_ms\":-1,\"x\":0,\"y\":0,\"width\":0,"
                 "\"height\":0,\"canvas_width\":1920,\"canvas_height\":1080,\"buffer\":0}");
        emitf(p, "{\"type\":\"state\",\"state\":\"ended\",\"reason\":\"stopped\"}");
    }
    return MAML_OK;
}

int maml_set_audio_track(maml_player *p, int i) {
    if (p == NULL) return MAML_ERR_INVALID;
    logf_json("{\"ev\":\"set_audio_track\",\"index\":%d}", i);
    p->audio = i;
    return MAML_OK;
}

int maml_set_subtitle_track(maml_player *p, int i) {
    if (p == NULL) return MAML_ERR_INVALID;
    logf_json("{\"ev\":\"set_subtitle_track\",\"index\":%d}", i);
    pthread_mutex_lock(&p->lock);
    p->subtitle = i;
    pthread_mutex_unlock(&p->lock);
    return MAML_OK;
}

int maml_set_video_rect(maml_player *p, int x, int y, int w, int h) {
    if (p == NULL || w < 0 || h < 0) return MAML_ERR_INVALID;
    logf_json("{\"ev\":\"set_video_rect\",\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d}", x, y, w, h);
    pthread_mutex_lock(&p->lock);
    p->rect[0] = x; p->rect[1] = y; p->rect[2] = w; p->rect[3] = h;
    pthread_mutex_unlock(&p->lock);
    return MAML_OK;
}

int maml_set_speed(maml_player *p, double s) {
    if (p == NULL || s <= 0) return MAML_ERR_INVALID;
    logf_json("{\"ev\":\"set_speed\",\"speed\":%.3f}", s);
    p->speed = s;
    return MAML_OK;
}

int maml_set_audio_delay_ms(maml_player *p, int ms) {
    if (p == NULL) return MAML_ERR_INVALID;
    logf_json("{\"ev\":\"set_audio_delay_ms\",\"ms\":%d}", ms);
    p->audio_delay_ms = ms;
    return MAML_OK;
}

int maml_set_ui_visible(maml_player *p, int visible) {
    if (p == NULL) return MAML_ERR_INVALID;
    logf_json("{\"ev\":\"set_ui_visible\",\"visible\":%d}", visible);
    return MAML_OK;
}

char *maml_get_state_json(maml_player *p) {
    if (p == NULL) return NULL;
    char *out = malloc(1024);
    if (out == NULL) return NULL;
    pthread_mutex_lock(&p->lock);
    snprintf(out, 1024,
             "{\"stub\":true,\"state\":\"%s\",\"position_ms\":%" PRId64 ",\"duration_ms\":%" PRId64
             ",\"speed\":%.3f,\"audio_delay_ms\":%d,\"selected\":{\"audio\":%d,\"subtitle\":%d},"
             "\"rect\":[%d,%d,%d,%d],\"drm_fd\":%d,\"opens\":%d,\"frees\":%ld}",
             p->state, p->position_ms, p->duration_ms, p->speed, p->audio_delay_ms, p->audio, p->subtitle, p->rect[0],
             p->rect[1], p->rect[2], p->rect[3], p->drm_fd, p->open_count, __atomic_load_n(&stub_frees, __ATOMIC_SEQ_CST));
    pthread_mutex_unlock(&p->lock);
    return out;
}

void maml_free(void *ptr) {
    if (ptr != NULL) __atomic_add_fetch(&stub_frees, 1, __ATOMIC_SEQ_CST);
    free(ptr);
}

void maml_destroy(maml_player *p) {
    if (p == NULL) return;
    maml_stop(p);
    pthread_mutex_lock(&p->lock);
    p->quit = true;
    pthread_cond_signal(&p->cond);
    pthread_mutex_unlock(&p->lock);
    pthread_join(p->thread, NULL);
    logf_json("{\"ev\":\"destroy\"}");
    free(p);
}
