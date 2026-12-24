// SPDX-License-Identifier: MIT
//
// aml_player_plugin: the flutter-pi plugin that hosts libmoonfin_aml (player/include/moonfin_aml.h).
//
// Compiled into flutter-pi (shell/build.sh, patch 0004 FLUTTERPI_EXTRA_PLUGIN_SOURCES). It:
//
//   1. loads libmoonfin_aml.so with dlopen from the bundle directory (flutter-pi's asset bundle path), or from
//      MOONFIN_AML_LIB, so the shell and the player build and ship separately. RTLD_LAZY: the real player links
//      libamcodec, whose audio_* symbols resolve nowhere on the box and are never called;
//   2. creates the player on flutter-pi's own DRM master fd, gbm_device_get_fd(flutterpi_get_gbm_device()), the fd
//      flutter-pi does its KMS commits with. The player never closes it;
//   3. serves the method channel "moonfin/aml_player" (StandardMethodCodec), one method per C call, and the event
//      channel "moonfin/aml_player/events", which carries each player event as its JSON string, unchanged except
//      for subtitle_bitmap (4);
//   4. turns subtitle_bitmap events into frames of external textures from flutter-pi's texture registry. The
//      event's "buffer" (a maml_rgba_buffer pointer) is replaced by "textureId"; the plugin owns and frees the
//      buffer (maml_free). The RGBA is premultiplied here, since Flutter composites textures as premultiplied.
//      The player sends cues seconds before they are due, so each picture gets the next of SUB_TEXTURES textures
//      and the app shows it when its time comes;
//   5. exports the output mode size as MOONFIN_OUTPUT_SIZE (e.g. "3840x2160") before the engine starts, and
//      returns it on getState as outputWidth / outputHeight (the live CRTC mode).
//
// Methods (arguments are a map; every player call answers its MAML_* return code as an int):
//   open {url, headers (map or JSON string, optional), startMs, options (map or JSON string, optional)}
//   play, pause, stop, seek {ms}, setAudioTrack {index}, setSubtitleTrack {index}, setVideoRect {x, y, w, h},
//   setSpeed {speed}, setAudioDelay {ms}, setUiVisible {visible: 0 or 1}
//   getState -> JSON string: the player's maml_get_state_json object plus outputWidth, outputHeight,
//               menuOutputWidth, menuOutputHeight, menuRefreshHz, subtitleTextureId, playerLoaded, playerLib
//   dispose  -> destroys the player (maml_destroy); the next call creates a new one
// A call when the library could not be loaded fails with PlatformException code "no_player".
//
// The plugin is MIT like flutter-pi. It includes player/include/moonfin_aml.h (GPL-2.0-or-later, the player's C API)
// for its types only; the player itself is a separate shared object.

#include <dlfcn.h>
#include <errno.h>
#include <gbm.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <xf86drm.h>
#include <xf86drmMode.h>

#include "egl.h"
#include "flutter-pi.h"
#include "gles.h"
#include "platformchannel.h"
#include "pluginregistry.h"
#include "texture_registry.h"

#include "moonfin_aml.h"

#define METHOD_CHANNEL "moonfin/aml_player"
#define EVENT_CHANNEL "moonfin/aml_player/events"
#define LOG(...) fprintf(stderr, "[aml_player] " __VA_ARGS__)

// The C API, resolved with dlsym. The typeof() of each declaration in moonfin_aml.h checks the signatures at
// compile time against the contract.
struct maml_api {
    __typeof__(&maml_create) create;
    __typeof__(&maml_open) open;
    __typeof__(&maml_play) play;
    __typeof__(&maml_pause) pause;
    __typeof__(&maml_seek) seek;
    __typeof__(&maml_stop) stop;
    __typeof__(&maml_set_audio_track) set_audio_track;
    __typeof__(&maml_set_subtitle_track) set_subtitle_track;
    __typeof__(&maml_set_video_rect) set_video_rect;
    __typeof__(&maml_set_speed) set_speed;
    __typeof__(&maml_set_audio_delay_ms) set_audio_delay_ms;
    __typeof__(&maml_set_ui_visible) set_ui_visible;
    __typeof__(&maml_get_state_json) get_state_json;
    __typeof__(&maml_free) free;
    __typeof__(&maml_destroy) destroy;
};

// Pictures kept at once. The player reads up to 8 s ahead, some 10 cues; animated ones need more.
#define SUB_TEXTURES 64

struct aml_plugin {
    struct flutterpi *flutterpi;
    pthread_mutex_t lock;
    void *lib;
    char lib_path[512];
    char lib_error[1200];  // room for the path and dlerror()
    struct maml_api api;
    maml_player *player;
    bool listening;
    unsigned long dropped_events;
    struct texture *sub_textures[SUB_TEXTURES];
    bool sub_filled[SUB_TEXTURES];
    int sub_count;             // textures created, all at once
    int sub_next;              // the next one to fill
    int64_t sub_texture_id;    // the one filled last
    int menu_width, menu_height;
    double menu_refresh;
};

static struct aml_plugin *g_plugin;

// ---------------------------------------------------------------------------------------------------------------
// Small string builder and std_value -> JSON (headers and options may come from Dart as maps).

struct sbuf {
    char *data;
    size_t len, cap;
    bool failed;
};

static void sb_reserve(struct sbuf *b, size_t extra) {
    if (b->failed || b->len + extra + 1 <= b->cap) {
        return;
    }
    size_t cap = b->cap ? b->cap : 256;
    while (cap < b->len + extra + 1) {
        cap *= 2;
    }
    char *p = realloc(b->data, cap);
    if (p == NULL) {
        b->failed = true;
        return;
    }
    b->data = p;
    b->cap = cap;
}

static void sb_put(struct sbuf *b, const char *s, size_t n) {
    sb_reserve(b, n);
    if (b->failed) {
        return;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
}

static void sb_puts(struct sbuf *b, const char *s) {
    sb_put(b, s, strlen(s));
}

static void sb_printf(struct sbuf *b, const char *fmt, ...) {
    char tmp[128];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n > 0) {
        sb_put(b, tmp, (size_t) n < sizeof tmp ? (size_t) n : sizeof tmp - 1);
    }
}

static void sb_json_string(struct sbuf *b, const char *s) {
    sb_puts(b, "\"");
    for (const unsigned char *p = (const unsigned char *) s; *p; p++) {
        switch (*p) {
            case '"': sb_puts(b, "\\\""); break;
            case '\\': sb_puts(b, "\\\\"); break;
            case '\n': sb_puts(b, "\\n"); break;
            case '\r': sb_puts(b, "\\r"); break;
            case '\t': sb_puts(b, "\\t"); break;
            default:
                if (*p < 0x20) {
                    sb_printf(b, "\\u%04x", *p);
                } else {
                    sb_put(b, (const char *) p, 1);
                }
        }
    }
    sb_puts(b, "\"");
}

static void sb_std_json(struct sbuf *b, const struct std_value *v) {
    switch (v->type) {
        case kStdNull: sb_puts(b, "null"); break;
        case kStdTrue: sb_puts(b, "true"); break;
        case kStdFalse: sb_puts(b, "false"); break;
        case kStdInt32: sb_printf(b, "%" PRId32, v->int32_value); break;
        case kStdInt64: sb_printf(b, "%" PRId64, v->int64_value); break;
        case kStdFloat64: sb_printf(b, "%.17g", v->float64_value); break;
        case kStdLargeInt:
        case kStdString: sb_json_string(b, v->string_value); break;
        case kStdList:
            sb_puts(b, "[");
            for (size_t i = 0; i < v->size; i++) {
                if (i) sb_puts(b, ",");
                sb_std_json(b, &v->list[i]);
            }
            sb_puts(b, "]");
            break;
        case kStdMap:
            sb_puts(b, "{");
            for (size_t i = 0; i < v->size; i++) {
                if (i) sb_puts(b, ",");
                if (v->keys[i].type == kStdString) {
                    sb_json_string(b, v->keys[i].string_value);
                } else {
                    // JSON object keys are strings; a non-string key is written as its JSON text.
                    struct sbuf k = { 0 };
                    sb_std_json(&k, &v->keys[i]);
                    sb_json_string(b, k.data ? k.data : "");
                    free(k.data);
                }
                sb_puts(b, ":");
                sb_std_json(b, &v->values[i]);
            }
            sb_puts(b, "}");
            break;
        default: sb_puts(b, "null"); break;
    }
}

// Returns a malloc'd JSON text for a map or JSON-string argument, NULL for null/absent.
static char *arg_as_json(struct std_value *v) {
    if (v == NULL || v->type == kStdNull) {
        return NULL;
    }
    if (v->type == kStdString) {
        return strdup(v->string_value);
    }
    struct sbuf b = { 0 };
    sb_std_json(&b, v);
    if (b.failed) {
        free(b.data);
        return NULL;
    }
    return b.data;
}

// ---------------------------------------------------------------------------------------------------------------
// Subtitle bitmaps as texture frames.

// GL textures can only be deleted with a context current. A frame destroyed on a thread without one (the platform
// thread, when a newer frame replaces it) goes on this list; the next resolve, which runs on the raster thread with
// the engine's context, deletes it.
static pthread_mutex_t graveyard_lock = PTHREAD_MUTEX_INITIALIZER;
static GLuint graveyard[4 * SUB_TEXTURES];
static int graveyard_n;

static void delete_texture_later_or_now(GLuint name) {
    if (eglGetCurrentContext() != EGL_NO_CONTEXT) {
        glDeleteTextures(1, &name);
        return;
    }
    pthread_mutex_lock(&graveyard_lock);
    if (graveyard_n < (int) (sizeof graveyard / sizeof graveyard[0])) {
        graveyard[graveyard_n++] = name;
    }
    pthread_mutex_unlock(&graveyard_lock);
}

static void empty_graveyard(void) {
    pthread_mutex_lock(&graveyard_lock);
    if (graveyard_n > 0) {
        glDeleteTextures(graveyard_n, graveyard);
        graveyard_n = 0;
    }
    pthread_mutex_unlock(&graveyard_lock);
}

struct sub_frame {
    void (*maml_free)(void *);
    maml_rgba_buffer *buf;  // NULL: a 1x1 transparent frame (the bitmap was cleared)
};

static void on_gl_frame_destroy(const struct texture_frame *frame, void *userdata) {
    (void) userdata;
    delete_texture_later_or_now(frame->gl.name);
}

static int on_sub_frame_resolve(size_t width, size_t height, void *userdata, struct texture_frame *frame_out) {
    struct sub_frame *sf = userdata;
    static const uint8_t clear_pixel[4] = { 0, 0, 0, 0 };
    const uint8_t *pixels = clear_pixel;
    int w = 1, h = 1;
    uint8_t *packed = NULL;
    GLuint name = 0;

    (void) width;
    (void) height;
    empty_graveyard();

    if (sf->buf != NULL && sf->buf->width > 0 && sf->buf->height > 0) {
        w = sf->buf->width;
        h = sf->buf->height;
        pixels = sf->buf->data;
        // GLES2 has no GL_UNPACK_ROW_LENGTH; pack rows when the stride is not width * 4.
        if (sf->buf->stride != w * 4) {
            packed = malloc((size_t) w * h * 4);
            if (packed != NULL) {
                for (int y = 0; y < h; y++) {
                    memcpy(packed + (size_t) y * w * 4, sf->buf->data + (size_t) y * sf->buf->stride, (size_t) w * 4);
                }
                pixels = packed;
            } else {
                w = h = 1;
                pixels = clear_pixel;
            }
        }
    }

    glGenTextures(1, &name);
    glBindTexture(GL_TEXTURE_2D, name);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glBindTexture(GL_TEXTURE_2D, 0);
    free(packed);

    // Never fail: flutter-pi's texture_registry.c dereferences the frame after a failed resolve.
    frame_out->gl.target = GL_TEXTURE_2D;
    frame_out->gl.name = name;
    frame_out->gl.format = GL_RGBA8_OES;
    frame_out->gl.width = w;
    frame_out->gl.height = h;
    frame_out->destroy = on_gl_frame_destroy;
    frame_out->userdata = NULL;
    return 0;
}

static void on_sub_frame_unresolved_destroy(void *userdata) {
    struct sub_frame *sf = userdata;
    if (sf->buf != NULL) {
        sf->maml_free(sf->buf);
    }
    free(sf);
}

static void premultiply(maml_rgba_buffer *buf) {
    for (int y = 0; y < buf->height; y++) {
        uint8_t *p = buf->data + (size_t) y * buf->stride;
        for (int x = 0; x < buf->width; x++, p += 4) {
            unsigned a = p[3];
            if (a != 255) {
                p[0] = (uint8_t) ((p[0] * a + 127) / 255);
                p[1] = (uint8_t) ((p[1] * a + 127) / 255);
                p[2] = (uint8_t) ((p[2] * a + 127) / 255);
            }
        }
    }
}

// Needs the engine, on its platform thread (texture registration): called from method calls, which only arrive once
// it runs.
static void ensure_sub_textures_locked(struct aml_plugin *p) {
    if (p->sub_count > 0) {
        return;
    }
    while (p->sub_count < SUB_TEXTURES) {
        struct texture *t = flutterpi_create_texture(p->flutterpi);
        if (t == NULL) {
            LOG("could not create subtitle texture %d\n", p->sub_count);
            break;
        }
        p->sub_textures[p->sub_count++] = t;
    }
    LOG("%d subtitle textures\n", p->sub_count);
}

// Takes buf (NULL: a 1x1 transparent frame). Returns 0, or an errno with buf still the caller's.
static int push_sub_frame_locked(struct aml_plugin *p, int slot, maml_rgba_buffer *buf) {
    struct sub_frame *sf = calloc(1, sizeof *sf);
    if (sf == NULL) {
        return ENOMEM;
    }
    sf->maml_free = p->api.free;
    sf->buf = buf;
    int ok = texture_push_unresolved_frame(
        p->sub_textures[slot],
        &(struct unresolved_texture_frame){
            .resolve = on_sub_frame_resolve,
            .destroy = on_sub_frame_unresolved_destroy,
            .userdata = sf,
        }
    );
    if (ok != 0) {
        LOG("texture_push_unresolved_frame: %s\n", strerror(ok));
    }
    p->sub_filled[slot] = buf != NULL;
    return 0;
}

// Gives the pictures' memory back.
static void empty_sub_textures_locked(struct aml_plugin *p) {
    for (int i = 0; i < p->sub_count; i++) {
        if (p->sub_filled[i]) {
            push_sub_frame_locked(p, i, NULL);
        }
    }
}

// Finds `"key"` followed by `:` and an unsigned integer. Returns the start of the key and sets *end past the number.
static const char *find_uint_field(const char *json, const char *key, uint64_t *value_out, const char **end) {
    char pattern[64];
    snprintf(pattern, sizeof pattern, "\"%s\"", key);
    const char *k = strstr(json, pattern);
    if (k == NULL) {
        return NULL;
    }
    const char *q = k + strlen(pattern);
    while (*q == ' ' || *q == '\t') q++;
    if (*q != ':') return NULL;
    q++;
    while (*q == ' ' || *q == '\t') q++;
    char *num_end;
    errno = 0;
    unsigned long long v = strtoull(q, &num_end, 10);
    if (num_end == q || errno != 0) return NULL;
    *value_out = v;
    *end = num_end;
    return k;
}

// Called on the player's event thread with the plugin lock not held.
static char *handle_subtitle_bitmap(struct aml_plugin *p, const char *json) {
    uint64_t addr = 0;
    const char *end = NULL;
    const char *key = find_uint_field(json, "buffer", &addr, &end);
    if (key == NULL) {
        return NULL;  // not the shape the header documents; forward it unchanged
    }
    maml_rgba_buffer *buf = (maml_rgba_buffer *) (uintptr_t) addr;
    int64_t texture_id = -1;

    pthread_mutex_lock(&p->lock);
    if (buf == NULL) {
        // A clear is timed like any cue, so the app acts on it. Only "clear now" (a track switch) drops the pictures.
        if (strstr(json, "\"start_ms\":-1") != NULL) {
            empty_sub_textures_locked(p);
        }
    } else if (p->sub_count > 0) {
        int slot = p->sub_next;
        premultiply(buf);
        if (push_sub_frame_locked(p, slot, buf) == 0) {
            buf = NULL;  // owned by the frame now
            p->sub_next = (slot + 1) % p->sub_count;
            texture_id = p->sub_texture_id = texture_get_id(p->sub_textures[slot]);
        }
    }
    pthread_mutex_unlock(&p->lock);
    if (buf != NULL && p->api.free != NULL) {
        p->api.free(buf);
    }

    struct sbuf b = { 0 };
    sb_put(&b, json, (size_t) (key - json));
    sb_printf(&b, "\"textureId\":%" PRId64, texture_id);
    sb_puts(&b, end);
    return b.data;
}

static void on_player_event(void *user, const char *event_json) {
    struct aml_plugin *p = user;
    char *rewritten = NULL;

    if (strstr(event_json, "\"subtitle_bitmap\"") != NULL) {
        rewritten = handle_subtitle_bitmap(p, event_json);
    }

    pthread_mutex_lock(&p->lock);
    bool listening = p->listening;
    if (!listening) {
        p->dropped_events++;
    }
    pthread_mutex_unlock(&p->lock);

    if (listening) {
        const char *out = rewritten != NULL ? rewritten : event_json;
        platch_send_success_event_std(EVENT_CHANNEL, &STDSTRING((char *) out));
    }
    free(rewritten);
}

// ---------------------------------------------------------------------------------------------------------------
// Library and player lifetime.

static void load_library(struct aml_plugin *p) {
    const char *path = getenv("MOONFIN_AML_LIB");
    if (path != NULL && *path) {
        snprintf(p->lib_path, sizeof p->lib_path, "%s", path);
    } else {
        snprintf(p->lib_path, sizeof p->lib_path, "%s/libmoonfin_aml.so", flutterpi_get_asset_bundle_path(p->flutterpi));
    }
    p->lib = dlopen(p->lib_path, RTLD_LAZY | RTLD_LOCAL);
    if (p->lib == NULL) {
        snprintf(p->lib_error, sizeof p->lib_error, "dlopen %s: %s", p->lib_path, dlerror());
        LOG("%s\n", p->lib_error);
        return;
    }
#define SYM(field, name)                                                              \
    do {                                                                              \
        *(void **) &p->api.field = dlsym(p->lib, name);                               \
        if (p->api.field == NULL) {                                                   \
            snprintf(p->lib_error, sizeof p->lib_error, "%s lacks %s", p->lib_path, name); \
            goto fail;                                                                \
        }                                                                             \
    } while (0)
    SYM(create, "maml_create");
    SYM(open, "maml_open");
    SYM(play, "maml_play");
    SYM(pause, "maml_pause");
    SYM(seek, "maml_seek");
    SYM(stop, "maml_stop");
    SYM(set_audio_track, "maml_set_audio_track");
    SYM(set_subtitle_track, "maml_set_subtitle_track");
    SYM(set_video_rect, "maml_set_video_rect");
    SYM(set_speed, "maml_set_speed");
    SYM(set_audio_delay_ms, "maml_set_audio_delay_ms");
    SYM(set_ui_visible, "maml_set_ui_visible");
    SYM(get_state_json, "maml_get_state_json");
    SYM(free, "maml_free");
    SYM(destroy, "maml_destroy");
#undef SYM
    LOG("loaded %s\n", p->lib_path);
    return;

fail:
    LOG("%s\n", p->lib_error);
    dlclose(p->lib);
    p->lib = NULL;
    memset(&p->api, 0, sizeof p->api);
}

static int drm_fd(struct aml_plugin *p) {
    return gbm_device_get_fd(flutterpi_get_gbm_device(p->flutterpi));
}

static maml_player *ensure_player_locked(struct aml_plugin *p) {
    if (p->player == NULL && p->lib != NULL) {
        int fd = drm_fd(p);
        p->player = p->api.create(fd, on_player_event, p);
        LOG("maml_create(drm_fd %d) -> %p\n", fd, (void *) p->player);
    }
    return p->player;
}

// The live mode of the CRTC that scans out (the player may have changed it), else flutter-pi's own mode.
static void live_output_size(struct aml_plugin *p, int *w, int *h) {
    *w = p->menu_width;
    *h = p->menu_height;
    drmModeRes *res = drmModeGetResources(drm_fd(p));
    if (res == NULL) {
        return;
    }
    for (int i = 0; i < res->count_crtcs; i++) {
        drmModeCrtc *crtc = drmModeGetCrtc(drm_fd(p), res->crtcs[i]);
        if (crtc != NULL) {
            bool valid = crtc->mode_valid && crtc->mode.hdisplay > 0;
            if (valid) {
                *w = crtc->mode.hdisplay;
                *h = crtc->mode.vdisplay;
            }
            drmModeFreeCrtc(crtc);
            if (valid) {
                break;
            }
        }
    }
    drmModeFreeResources(res);
}

// ---------------------------------------------------------------------------------------------------------------
// Method channel.

static struct std_value *arg(struct platch_obj *obj, const char *key) {
    if (obj->std_arg.type != kStdMap) {
        return NULL;
    }
    return stdmap_get_str(&obj->std_arg, (char *) key);
}

static bool arg_int(struct platch_obj *obj, const char *key, int64_t *out) {
    struct std_value *v = arg(obj, key);
    if (v == NULL) return false;
    if (STDVALUE_IS_INT(*v)) {
        *out = STDVALUE_AS_INT(*v);
        return true;
    }
    if (STDVALUE_IS_FLOAT(*v)) {
        *out = (int64_t) (STDVALUE_AS_FLOAT(*v) + (STDVALUE_AS_FLOAT(*v) >= 0 ? 0.5 : -0.5));
        return true;
    }
    return false;
}

static bool arg_double(struct platch_obj *obj, const char *key, double *out) {
    struct std_value *v = arg(obj, key);
    if (v == NULL || !STDVALUE_IS_NUM(*v)) return false;
    *out = STDVALUE_IS_INT(*v) ? (double) STDVALUE_AS_INT(*v) : STDVALUE_AS_FLOAT(*v);
    return true;
}

static void respond_int(const FlutterPlatformMessageResponseHandle *h, int64_t v) {
    platch_respond_success_std(h, &STDINT64(v));
}

static void respond_get_state(struct aml_plugin *p, const FlutterPlatformMessageResponseHandle *h) {
    int ow, oh;
    live_output_size(p, &ow, &oh);
    struct sbuf b = { 0 };
    sb_printf(&b, "{\"outputWidth\":%d,\"outputHeight\":%d", ow, oh);
    sb_printf(&b, ",\"menuOutputWidth\":%d,\"menuOutputHeight\":%d", p->menu_width, p->menu_height);
    sb_printf(&b, ",\"menuRefreshHz\":%.3f", p->menu_refresh);
    pthread_mutex_lock(&p->lock);
    sb_printf(&b, ",\"subtitleTextureId\":%" PRId64, p->sub_texture_id);
    sb_printf(&b, ",\"droppedEvents\":%lu", p->dropped_events);
    sb_printf(&b, ",\"playerLoaded\":%s,\"playerLib\":", p->lib != NULL ? "true" : "false");
    sb_json_string(&b, p->lib != NULL ? p->lib_path : p->lib_error);
    maml_player *player = p->player;
    pthread_mutex_unlock(&p->lock);
    // Called without the plugin lock: the player may hold its own lock while its event thread waits for ours in
    // on_player_event. Method calls (dispose included) all run on the platform thread, so the player cannot be
    // destroyed in between.
    char *state = player != NULL ? p->api.get_state_json(player) : NULL;
    if (state != NULL) {
        // Merge the player's object: drop its opening brace and append its members.
        const char *s = state;
        while (*s == ' ' || *s == '\n' || *s == '\t') s++;
        if (*s == '{') {
            s++;
            while (*s == ' ' || *s == '\n' || *s == '\t') s++;
            if (*s != '}') sb_puts(&b, ",");
            sb_puts(&b, s);
        } else {
            sb_puts(&b, ",\"player\":");
            sb_puts(&b, state);
            sb_puts(&b, "}");
        }
        p->api.free(state);
    } else {
        sb_puts(&b, "}");
    }
    platch_respond_success_std(h, &STDSTRING(b.data ? b.data : "{}"));
    free(b.data);
}

static void on_method_call(void *userdata, const FlutterPlatformMessage *message) {
    struct aml_plugin *p = userdata;
    const FlutterPlatformMessageResponseHandle *h = message->response_handle;
    struct platch_obj obj;

    int ok = platch_decode(message->message, message->message_size, kStandardMethodCall, &obj);
    if (ok != 0) {
        platch_respond_error_std(h, "malformed", "could not decode the method call", NULL);
        return;
    }
    const char *m = obj.method;

    if (strcmp(m, "getState") == 0) {
        respond_get_state(p, h);
        goto out;
    }
    if (p->lib == NULL) {
        platch_respond_error_std(h, "no_player", p->lib_error, NULL);
        goto out;
    }

    pthread_mutex_lock(&p->lock);
    if (strcmp(m, "dispose") == 0) {
        maml_player *player = p->player;
        p->player = NULL;
        pthread_mutex_unlock(&p->lock);
        if (player != NULL) {
            p->api.destroy(player);  // joins the player's threads; events stop before it returns
        }
        respond_int(h, MAML_OK);
        goto out;
    }
    ensure_sub_textures_locked(p);
    maml_player *pl = ensure_player_locked(p);
    pthread_mutex_unlock(&p->lock);
    if (pl == NULL) {
        platch_respond_error_std(h, "no_player", "maml_create failed", NULL);
        goto out;
    }

    int64_t a, b, c, d;
    double f;
    if (strcmp(m, "open") == 0) {
        struct std_value *url = arg(&obj, "url");
        if (url == NULL || url->type != kStdString) {
            platch_respond_illegal_arg_std(h, "open needs a url string");
            goto out;
        }
        int64_t start = 0;
        arg_int(&obj, "startMs", &start);
        char *headers = arg_as_json(arg(&obj, "headers"));
        char *options = arg_as_json(arg(&obj, "options"));
        int rc = p->api.open(pl, url->string_value, headers, start, options);
        free(headers);
        free(options);
        respond_int(h, rc);
    } else if (strcmp(m, "play") == 0) {
        respond_int(h, p->api.play(pl));
    } else if (strcmp(m, "pause") == 0) {
        respond_int(h, p->api.pause(pl));
    } else if (strcmp(m, "stop") == 0) {
        int stopped = p->api.stop(pl);
        pthread_mutex_lock(&p->lock);
        empty_sub_textures_locked(p);
        pthread_mutex_unlock(&p->lock);
        respond_int(h, stopped);
    } else if (strcmp(m, "seek") == 0) {
        if (!arg_int(&obj, "ms", &a)) {
            platch_respond_illegal_arg_std(h, "seek needs ms");
        } else {
            respond_int(h, p->api.seek(pl, a));
        }
    } else if (strcmp(m, "setAudioTrack") == 0) {
        if (!arg_int(&obj, "index", &a)) {
            platch_respond_illegal_arg_std(h, "setAudioTrack needs index");
        } else {
            respond_int(h, p->api.set_audio_track(pl, (int) a));
        }
    } else if (strcmp(m, "setSubtitleTrack") == 0) {
        if (!arg_int(&obj, "index", &a)) {
            platch_respond_illegal_arg_std(h, "setSubtitleTrack needs index (-1 = off)");
        } else {
            respond_int(h, p->api.set_subtitle_track(pl, (int) a));
        }
    } else if (strcmp(m, "setVideoRect") == 0) {
        if (!arg_int(&obj, "x", &a) || !arg_int(&obj, "y", &b) || !arg_int(&obj, "w", &c) || !arg_int(&obj, "h", &d)) {
            platch_respond_illegal_arg_std(h, "setVideoRect needs x, y, w, h in output pixels");
        } else {
            respond_int(h, p->api.set_video_rect(pl, (int) a, (int) b, (int) c, (int) d));
        }
    } else if (strcmp(m, "setSpeed") == 0) {
        if (!arg_double(&obj, "speed", &f)) {
            platch_respond_illegal_arg_std(h, "setSpeed needs speed");
        } else {
            respond_int(h, p->api.set_speed(pl, f));
        }
    } else if (strcmp(m, "setAudioDelay") == 0) {
        if (!arg_int(&obj, "ms", &a)) {
            platch_respond_illegal_arg_std(h, "setAudioDelay needs ms");
        } else {
            respond_int(h, p->api.set_audio_delay_ms(pl, (int) a));
        }
    } else if (strcmp(m, "setUiVisible") == 0) {
        if (!arg_int(&obj, "visible", &a)) {
            platch_respond_illegal_arg_std(h, "setUiVisible needs visible (0 or 1)");
        } else {
            respond_int(h, p->api.set_ui_visible(pl, a != 0));
        }
    } else {
        platch_respond_not_implemented(h);
    }

out:
    platch_free_obj(&obj);
}

static void on_event_channel_call(void *userdata, const FlutterPlatformMessage *message) {
    struct aml_plugin *p = userdata;
    struct platch_obj obj;

    int ok = platch_decode(message->message, message->message_size, kStandardMethodCall, &obj);
    if (ok != 0) {
        platch_respond_error_std(message->response_handle, "malformed", "could not decode the call", NULL);
        return;
    }
    if (strcmp(obj.method, "listen") == 0 || strcmp(obj.method, "cancel") == 0) {
        pthread_mutex_lock(&p->lock);
        p->listening = strcmp(obj.method, "listen") == 0;
        pthread_mutex_unlock(&p->lock);
        platch_respond_success_std(message->response_handle, &STDNULL);
    } else {
        platch_respond_not_implemented(message->response_handle);
    }
    platch_free_obj(&obj);
}

// ---------------------------------------------------------------------------------------------------------------

static enum plugin_init_result aml_init(struct flutterpi *flutterpi, void **userdata_out) {
    struct aml_plugin *p = calloc(1, sizeof *p);
    if (p == NULL) {
        return PLUGIN_INIT_RESULT_ERROR;
    }
    p->flutterpi = flutterpi;
    p->sub_texture_id = -1;
    pthread_mutex_init(&p->lock, NULL);

    flutterpi_get_output_mode(flutterpi, &p->menu_width, &p->menu_height, &p->menu_refresh);
    char size[32];
    snprintf(size, sizeof size, "%dx%d", p->menu_width, p->menu_height);
    // Before the engine starts, so Dart's Platform.environment sees it.
    setenv("MOONFIN_OUTPUT_SIZE", size, 1);
    LOG("MOONFIN_OUTPUT_SIZE=%s (%.3f Hz), DRM fd %d\n", size, p->menu_refresh, drm_fd(p));

    load_library(p);

    // init and deinit run with the plugin registry locked: use the _locked variants (the others deadlock here).
    struct plugin_registry *reg = flutterpi_get_plugin_registry(flutterpi);
    if (plugin_registry_set_receiver_v2_locked(reg, METHOD_CHANNEL, on_method_call, p) != 0 ||
        plugin_registry_set_receiver_v2_locked(reg, EVENT_CHANNEL, on_event_channel_call, p) != 0) {
        free(p);
        return PLUGIN_INIT_RESULT_ERROR;
    }
    g_plugin = p;
    *userdata_out = p;
    return PLUGIN_INIT_RESULT_INITIALIZED;
}

static void aml_deinit(struct flutterpi *flutterpi, void *userdata) {
    struct aml_plugin *p = userdata;
    struct plugin_registry *reg = flutterpi_get_plugin_registry(flutterpi);
    plugin_registry_remove_receiver_v2_locked(reg, METHOD_CHANNEL);
    plugin_registry_remove_receiver_v2_locked(reg, EVENT_CHANNEL);
    pthread_mutex_lock(&p->lock);
    p->listening = false;
    maml_player *player = p->player;
    p->player = NULL;
    pthread_mutex_unlock(&p->lock);
    if (player != NULL) {
        LOG("destroying the player (restores what it changed)\n");
        p->api.destroy(player);
    }
    for (int i = 0; i < p->sub_count; i++) {
        texture_destroy(p->sub_textures[i]);
    }
    g_plugin = NULL;
    // maml_destroy joined the player's threads, so no event callback can still hold p. The library itself stays
    // loaded: dlclose buys nothing at exit, and a library that left a thread behind would crash on unload.
    pthread_mutex_destroy(&p->lock);
    free(p);
}

FLUTTERPI_PLUGIN("moonfin aml_player", moonfin_aml_player, aml_init, aml_deinit)
