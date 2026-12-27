// SPDX-License-Identifier: MIT
//
// Test doubles for the shell plugins; see fakes.h.

#define _GNU_SOURCE
#include "fakes.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <gbm.h>
#include <libcec/cecc.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#include "flutter-pi.h"
#include "texture_registry.h"

// Defined in flutter-pi's platformchannel.c but not declared in its header.
int platch_decode_value_std(const uint8_t **pbuffer, size_t *premaining, struct std_value *value_out);
int platch_free_value_std(struct std_value *value);

int fake_failures;
int fake_checks;

uint64_t fake_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000u + (uint64_t) ts.tv_nsec / 1000000u;
}

void fake_sleep_ms(int ms) {
    struct timespec ts = { .tv_sec = ms / 1000, .tv_nsec = (long) (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

// flutter-pi.c defines this global; platformchannel.c passes it to flutterpi_send_platform_message.
struct flutterpi *flutterpi = NULL;
static struct flutterpi *const FAKE_FP = (struct flutterpi *) 0x1;

// ---------------------------------------------------------------------------------------------------------------
// Static plugin registry (FLUTTERPI_PLUGIN constructors) and receivers.

static const struct flutterpi_plugin_v2 *plugins[16];
static int n_plugins;

void static_plugin_registry_add_plugin(const struct flutterpi_plugin_v2 *plugin) {
    if (n_plugins < 16) plugins[n_plugins++] = plugin;
}

void static_plugin_registry_remove_plugin(const char *name) {
    (void) name;
}

const struct flutterpi_plugin_v2 *fake_find_plugin(const char *name) {
    for (int i = 0; i < n_plugins; i++) {
        if (strcmp(plugins[i]->name, name) == 0) return plugins[i];
    }
    return NULL;
}

struct receiver {
    char channel[64];
    platform_message_callback_v2_t cb;
    void *userdata;
};
static struct receiver receivers[16];
static int n_receivers;
static struct plugin_registry *const FAKE_REGISTRY = (struct plugin_registry *) 0x2;

struct plugin_registry *flutterpi_get_plugin_registry(struct flutterpi *fp) {
    (void) fp;
    return FAKE_REGISTRY;
}

int plugin_registry_set_receiver_v2_locked(
    struct plugin_registry *registry,
    const char *channel,
    platform_message_callback_v2_t callback,
    void *userdata
) {
    (void) registry;
    for (int i = 0; i < n_receivers; i++) {
        if (strcmp(receivers[i].channel, channel) == 0) {
            receivers[i].cb = callback;
            receivers[i].userdata = userdata;
            return 0;
        }
    }
    if (n_receivers == 16) return ENOMEM;
    snprintf(receivers[n_receivers].channel, sizeof receivers[0].channel, "%s", channel);
    receivers[n_receivers].cb = callback;
    receivers[n_receivers].userdata = userdata;
    n_receivers++;
    return 0;
}

int plugin_registry_remove_receiver_v2_locked(struct plugin_registry *registry, const char *channel) {
    (void) registry;
    for (int i = 0; i < n_receivers; i++) {
        if (strcmp(receivers[i].channel, channel) == 0) {
            receivers[i] = receivers[--n_receivers];
            return 0;
        }
    }
    return EINVAL;
}

platform_message_callback_v2_t fake_receiver(const char *channel, void **userdata_out) {
    for (int i = 0; i < n_receivers; i++) {
        if (strcmp(receivers[i].channel, channel) == 0) {
            *userdata_out = receivers[i].userdata;
            return receivers[i].cb;
        }
    }
    return NULL;
}

// The response the receiver gave, captured by flutterpi_respond_to_platform_message.
static uint8_t *last_response;
static size_t last_response_size;

int flutterpi_respond_to_platform_message(const FlutterPlatformMessageResponseHandle *handle, const uint8_t *message, size_t size) {
    (void) handle;
    free(last_response);
    last_response = malloc(size ? size : 1);
    if (size > 0) memcpy(last_response, message, size);
    last_response_size = size;
    return 0;
}

// flutter-pi's platch_decode reads the envelope byte of a StandardMethodCodec response inverted (it treats 0 as
// an error, while the codec and flutter-pi's own encoder use 0 for success) and platch_free_obj does not free a
// decoded response, so the tests decode responses and events here.
int fake_decode_response(const uint8_t *buf, size_t size, struct platch_obj *o) {
    memset(o, 0, sizeof *o);
    o->codec = kStandardMethodCallResponse;
    if (size < 1) return EBADMSG;
    const uint8_t *cursor = buf + 1;
    size_t remaining = size - 1;
    if (buf[0] == 0) {
        o->success = true;
        return platch_decode_value_std(&cursor, &remaining, &o->std_result);
    }
    struct std_value code = STDNULL, msg = STDNULL;
    o->success = false;
    o->std_error_details = STDNULL;
    if (platch_decode_value_std(&cursor, &remaining, &code) != 0 || platch_decode_value_std(&cursor, &remaining, &msg) != 0 ||
        platch_decode_value_std(&cursor, &remaining, &o->std_error_details) != 0) {
        platch_free_value_std(&code);
        platch_free_value_std(&msg);
        return EBADMSG;
    }
    o->error_code = code.type == kStdString ? code.string_value : NULL;
    o->error_msg = msg.type == kStdString ? msg.string_value : NULL;
    if (code.type != kStdString) platch_free_value_std(&code);
    if (msg.type != kStdString) platch_free_value_std(&msg);
    return 0;
}

void fake_free_response(struct platch_obj *o) {
    if (o->codec != kStandardMethodCallResponse) return;
    if (o->success) {
        platch_free_value_std(&o->std_result);
    } else {
        free(o->error_code);
        free(o->error_msg);
        platch_free_value_std(&o->std_error_details);
    }
    o->codec = kNotImplemented;
}

long fake_call_raw(const char *channel, const uint8_t *bytes, size_t size, struct platch_obj *response_out) {
    void *ud;
    platform_message_callback_v2_t cb = fake_receiver(channel, &ud);
    if (cb == NULL) return -1;
    free(last_response);
    last_response = NULL;
    last_response_size = 0;
    FlutterPlatformMessage msg = {
        .struct_size = sizeof msg,
        .channel = channel,
        .message = bytes,
        .message_size = size,
        .response_handle = (const FlutterPlatformMessageResponseHandle *) 0x3,
    };
    cb(ud, &msg);
    if (last_response == NULL) return -1;
    if (response_out != NULL) {
        memset(response_out, 0, sizeof *response_out);
        response_out->codec = kNotImplemented;
        if (last_response_size > 0 && fake_decode_response(last_response, last_response_size, response_out) != 0) {
            return -1;
        }
    }
    return (long) last_response_size;
}

long fake_call(const char *channel, const char *method, struct std_value *arg, struct platch_obj *response_out) {
    struct platch_obj call = {
        .codec = kStandardMethodCall,
        .method = (char *) method,
        .std_arg = arg != NULL ? *arg : STDNULL,
    };
    uint8_t *buf = NULL;
    size_t size = 0;
    if (platch_encode(&call, &buf, &size) != 0) return -1;
    long n = fake_call_raw(channel, buf, size, response_out);
    free(buf);
    return n;
}

// Messages to Dart (event channels).
static pthread_mutex_t sent_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sent_cond = PTHREAD_COND_INITIALIZER;
static struct fake_sent_message sent[4096];
static int n_sent;

int flutterpi_send_platform_message(
    struct flutterpi *fp,
    const char *channel,
    const uint8_t *restrict message,
    size_t message_size,
    FlutterPlatformMessageResponseHandle *responsehandle
) {
    (void) fp;
    (void) responsehandle;
    pthread_mutex_lock(&sent_lock);
    if (n_sent < 4096) {
        snprintf(sent[n_sent].channel, sizeof sent[0].channel, "%s", channel);
        sent[n_sent].data = malloc(message_size ? message_size : 1);
        memcpy(sent[n_sent].data, message, message_size);
        sent[n_sent].size = message_size;
        n_sent++;
        pthread_cond_broadcast(&sent_cond);
    }
    pthread_mutex_unlock(&sent_lock);
    return 0;
}

int fake_sent_count(void) {
    pthread_mutex_lock(&sent_lock);
    int n = n_sent;
    pthread_mutex_unlock(&sent_lock);
    return n;
}

bool fake_sent_get(int i, struct fake_sent_message *out) {
    pthread_mutex_lock(&sent_lock);
    bool ok = i >= 0 && i < n_sent;
    if (ok) *out = sent[i];
    pthread_mutex_unlock(&sent_lock);
    return ok;
}

void fake_sent_clear(void) {
    pthread_mutex_lock(&sent_lock);
    for (int i = 0; i < n_sent; i++) free(sent[i].data);
    n_sent = 0;
    pthread_mutex_unlock(&sent_lock);
}

int fake_wait_sent(const char *channel, int n, int timeout_ms) {
    uint64_t deadline = fake_now_ms() + (uint64_t) timeout_ms;
    for (;;) {
        int seen = 0;
        pthread_mutex_lock(&sent_lock);
        for (int i = 0; i < n_sent; i++) {
            if (strcmp(sent[i].channel, channel) == 0) seen++;
        }
        pthread_mutex_unlock(&sent_lock);
        if (seen >= n || fake_now_ms() >= deadline) return seen;
        fake_run_tasks();
        fake_sleep_ms(5);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Platform tasks.

struct task {
    int (*cb)(void *);
    void *userdata;
};
static pthread_mutex_t task_lock = PTHREAD_MUTEX_INITIALIZER;
static struct task tasks[4096];
static int n_tasks;

// flutter-pi's event loop lock: its main thread holds it while it handles input, and posting a task takes it.
static pthread_mutex_t event_loop_lock = PTHREAD_MUTEX_INITIALIZER;

void fake_event_loop_lock(bool lock) {
    if (lock) {
        pthread_mutex_lock(&event_loop_lock);
    } else {
        pthread_mutex_unlock(&event_loop_lock);
    }
}

static int post_platform_task(int (*callback)(void *userdata), void *userdata);

int flutterpi_post_platform_task(int (*callback)(void *userdata), void *userdata) {
    pthread_mutex_lock(&event_loop_lock);
    int ok = post_platform_task(callback, userdata);
    pthread_mutex_unlock(&event_loop_lock);
    return ok;
}

static int post_platform_task(int (*callback)(void *userdata), void *userdata) {
    pthread_mutex_lock(&task_lock);
    if (n_tasks == 4096) {
        pthread_mutex_unlock(&task_lock);
        return ENOMEM;
    }
    tasks[n_tasks].cb = callback;
    tasks[n_tasks].userdata = userdata;
    n_tasks++;
    pthread_mutex_unlock(&task_lock);
    return 0;
}

int fake_run_tasks(void) {
    int ran = 0;
    for (;;) {
        pthread_mutex_lock(&task_lock);
        if (n_tasks == 0) {
            pthread_mutex_unlock(&task_lock);
            return ran;
        }
        struct task t = tasks[0];
        memmove(tasks, tasks + 1, sizeof tasks[0] * (size_t) (--n_tasks));
        pthread_mutex_unlock(&task_lock);
        t.cb(t.userdata);
        ran++;
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Display, GBM, DRM.

int fake_drm_fd = 42;
int fake_mode_w = 3840, fake_mode_h = 2160;
double fake_mode_hz = 60.0;
int fake_crtc_w, fake_crtc_h, fake_crtc_hz;
const char *fake_bundle_path = "/nonexistent-bundle";

const char *flutterpi_get_asset_bundle_path(struct flutterpi *fp) {
    (void) fp;
    return fake_bundle_path;
}

struct gbm_device *flutterpi_get_gbm_device(struct flutterpi *fp) {
    (void) fp;
    return (struct gbm_device *) 0x4;
}

int gbm_device_get_fd(struct gbm_device *gbm) {
    (void) gbm;
    return fake_drm_fd;
}

void flutterpi_get_output_mode(struct flutterpi *fp, int *w, int *h, double *hz) {
    (void) fp;
    *w = fake_mode_w;
    *h = fake_mode_h;
    *hz = fake_mode_hz;
}

static uint32_t fake_crtc_ids[1] = { 76 };

drmModeResPtr drmModeGetResources(int fd) {
    if (fd != fake_drm_fd) return NULL;
    drmModeResPtr r = calloc(1, sizeof *r);
    r->count_crtcs = 1;
    r->crtcs = fake_crtc_ids;
    return r;
}

void drmModeFreeResources(drmModeResPtr ptr) {
    free(ptr);
}

drmModeCrtcPtr drmModeGetCrtc(int fd, uint32_t crtc_id) {
    if (fd != fake_drm_fd) return NULL;
    drmModeCrtcPtr c = calloc(1, sizeof *c);
    c->crtc_id = crtc_id;
    c->mode_valid = fake_crtc_w > 0;
    c->mode.hdisplay = (uint16_t) fake_crtc_w;
    c->mode.vdisplay = (uint16_t) fake_crtc_h;
    c->mode.vrefresh = (uint32_t) fake_crtc_hz;
    return c;
}

void drmModeFreeCrtc(drmModeCrtcPtr ptr) {
    free(ptr);
}

// ---------------------------------------------------------------------------------------------------------------
// Textures and GL.

struct texture {
    int64_t id;
    pthread_mutex_t lock;
    bool has_pending;
    struct unresolved_texture_frame pending;
    bool has_resolved;
    struct texture_frame resolved;
};

static int n_textures, n_pushed, n_destroyed_unresolved;
static struct texture *last_texture;

struct texture *flutterpi_create_texture(struct flutterpi *fp) {
    (void) fp;
    struct texture *t = calloc(1, sizeof *t);
    t->id = 1000 + n_textures++;
    pthread_mutex_init(&t->lock, NULL);
    last_texture = t;
    return t;
}

int64_t texture_get_id(struct texture *t) {
    return t->id;
}

int texture_push_unresolved_frame(struct texture *t, const struct unresolved_texture_frame *frame) {
    last_texture = t;
    pthread_mutex_lock(&t->lock);
    if (t->has_pending) {
        // flutter-pi replaces a frame Flutter never picked up and destroys it unresolved
        t->pending.destroy(t->pending.userdata);
        __atomic_add_fetch(&n_destroyed_unresolved, 1, __ATOMIC_SEQ_CST);
    }
    t->pending = *frame;
    t->has_pending = true;
    __atomic_add_fetch(&n_pushed, 1, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&t->lock);
    return 0;
}

void texture_destroy(struct texture *t) {
    if (t->has_pending) t->pending.destroy(t->pending.userdata);
    if (t->has_resolved && t->resolved.destroy) t->resolved.destroy(&t->resolved, t->resolved.userdata);
    if (last_texture == t) last_texture = NULL;
    free(t);
}

int fake_texture_count(void) {
    return n_textures;
}
int fake_frames_pushed(void) {
    return __atomic_load_n(&n_pushed, __ATOMIC_SEQ_CST);
}
int fake_frames_destroyed_unresolved(void) {
    return __atomic_load_n(&n_destroyed_unresolved, __ATOMIC_SEQ_CST);
}

bool fake_egl_has_context;
int fake_probe_x, fake_probe_y;
static GLuint next_gl_name = 1;
static int gl_alive;
static struct fake_texture_frame_record upload;

EGLContext eglGetCurrentContext(void) {
    return fake_egl_has_context ? (EGLContext) 0x5 : EGL_NO_CONTEXT;
}

void glGenTextures(GLsizei n, GLuint *names) {
    for (GLsizei i = 0; i < n; i++) names[i] = next_gl_name++;
    gl_alive += n;
}

void glDeleteTextures(GLsizei n, const GLuint *names) {
    (void) names;
    gl_alive -= n;
}

void glBindTexture(GLenum target, GLuint name) {
    (void) target;
    (void) name;
}

void glTexParameteri(GLenum target, GLenum pname, GLint param) {
    (void) target;
    (void) pname;
    (void) param;
}

void glPixelStorei(GLenum pname, GLint param) {
    (void) pname;
    (void) param;
}

void glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border,
                  GLenum format, GLenum type, const void *pixels) {
    (void) target;
    (void) level;
    (void) internalformat;
    (void) border;
    (void) format;
    (void) type;
    const uint8_t *p = pixels;
    upload.width = width;
    upload.height = height;
    memcpy(upload.first_pixel, p, 4);
    if (fake_probe_x < width && fake_probe_y < height) {
        memcpy(upload.probe_pixel, p + ((size_t) fake_probe_y * (size_t) width + (size_t) fake_probe_x) * 4, 4);
    } else {
        memset(upload.probe_pixel, 0, 4);
    }
}

int fake_resolve_pending(struct fake_texture_frame_record *rec) {
    struct texture *t = last_texture;
    if (t == NULL) return -1;
    pthread_mutex_lock(&t->lock);
    if (!t->has_pending) {
        pthread_mutex_unlock(&t->lock);
        return -1;
    }
    struct unresolved_texture_frame f = t->pending;
    t->has_pending = false;
    pthread_mutex_unlock(&t->lock);

    bool had = fake_egl_has_context;
    fake_egl_has_context = true;  // the raster thread has the engine's context
    if (t->has_resolved && t->resolved.destroy) t->resolved.destroy(&t->resolved, t->resolved.userdata);
    struct texture_frame out = { 0 };
    int ok = f.resolve(0, 0, f.userdata, &out);
    f.destroy(f.userdata);  // flutter-pi frees the unresolved frame's userdata after resolving
    fake_egl_has_context = had;
    if (ok != 0) return -1;
    t->resolved = out;
    t->has_resolved = true;
    *rec = upload;
    return 0;
}

void fake_destroy_resolved(void) {
    struct texture *t = last_texture;
    if (t != NULL && t->has_resolved && t->resolved.destroy) {
        t->resolved.destroy(&t->resolved, t->resolved.userdata);
        t->has_resolved = false;
    }
}

int fake_gl_textures_alive(void) {
    return gl_alive;
}

// ---------------------------------------------------------------------------------------------------------------
// Key messages to the framework (raw_keyboard.c's rawkb_send_gtk_keyevent).

static pthread_mutex_t key_lock = PTHREAD_MUTEX_INITIALIZER;
static struct fake_key_message keys[4096];
static int n_keys;

int rawkb_send_gtk_keyevent(uint32_t unicode_scalar_values, uint32_t key_code, uint32_t scan_code, uint32_t modifiers,
                            bool is_down, int64_t specified_logical) {
    (void) unicode_scalar_values;
    (void) modifiers;
    pthread_mutex_lock(&key_lock);
    if (n_keys < 4096) {
        keys[n_keys++] = (struct fake_key_message){
            .keysym = key_code,
            .scan_code = scan_code,
            .is_down = is_down,
            .specified_logical = specified_logical,
            .t_ms = fake_now_ms(),
        };
    }
    pthread_mutex_unlock(&key_lock);
    return 0;
}

int fake_key_count(void) {
    pthread_mutex_lock(&key_lock);
    int n = n_keys;
    pthread_mutex_unlock(&key_lock);
    return n;
}

bool fake_key_get(int i, struct fake_key_message *out) {
    pthread_mutex_lock(&key_lock);
    bool ok = i >= 0 && i < n_keys;
    if (ok) *out = keys[i];
    pthread_mutex_unlock(&key_lock);
    return ok;
}

void fake_key_clear(void) {
    pthread_mutex_lock(&key_lock);
    n_keys = 0;
    pthread_mutex_unlock(&key_lock);
}

// ---------------------------------------------------------------------------------------------------------------
// libcec (the C API of cecc.h).

bool fake_cec_open_ok = true;
static pthread_mutex_t cec_lock = PTHREAD_MUTEX_INITIALIZER;
static struct fake_cec_call cec_calls[1024];
static int n_cec_calls;
static libcec_configuration *cec_config;
static bool cec_is_open;

static void cec_record(const char *name, int arg) {
    pthread_mutex_lock(&cec_lock);
    if (n_cec_calls < 1024) {
        snprintf(cec_calls[n_cec_calls].name, sizeof cec_calls[0].name, "%s", name);
        cec_calls[n_cec_calls].arg = arg;
        cec_calls[n_cec_calls].t_ms = fake_now_ms();
        n_cec_calls++;
    }
    pthread_mutex_unlock(&cec_lock);
}

int fake_cec_call_count(void) {
    pthread_mutex_lock(&cec_lock);
    int n = n_cec_calls;
    pthread_mutex_unlock(&cec_lock);
    return n;
}

bool fake_cec_call_get(int i, struct fake_cec_call *out) {
    pthread_mutex_lock(&cec_lock);
    bool ok = i >= 0 && i < n_cec_calls;
    if (ok) *out = cec_calls[i];
    pthread_mutex_unlock(&cec_lock);
    return ok;
}

void fake_cec_calls_clear(void) {
    pthread_mutex_lock(&cec_lock);
    n_cec_calls = 0;
    pthread_mutex_unlock(&cec_lock);
}

int fake_cec_count_named(const char *name) {
    int n = 0;
    pthread_mutex_lock(&cec_lock);
    for (int i = 0; i < n_cec_calls; i++) {
        if (strcmp(cec_calls[i].name, name) == 0) n++;
    }
    pthread_mutex_unlock(&cec_lock);
    return n;
}

bool fake_cec_wait_open(int timeout_ms) {
    uint64_t deadline = fake_now_ms() + (uint64_t) timeout_ms;
    while (fake_now_ms() < deadline) {
        pthread_mutex_lock(&cec_lock);
        bool open = cec_is_open;
        pthread_mutex_unlock(&cec_lock);
        if (open) return true;
        fake_sleep_ms(5);
    }
    return false;
}

void libcec_clear_configuration(libcec_configuration *c) {
    memset(c, 0, sizeof *c);
    c->iPhysicalAddress = 0xffff;
    c->clientVersion = LIBCEC_VERSION_CURRENT;
}

libcec_connection_t libcec_initialise(libcec_configuration *configuration) {
    cec_config = configuration;
    cec_record("initialise", configuration->iPhysicalAddress);
    return (libcec_connection_t) 0x6;
}

void libcec_destroy(libcec_connection_t c) {
    (void) c;
    cec_record("destroy", 0);
}

int8_t libcec_detect_adapters(libcec_connection_t c, cec_adapter_descriptor *list, uint8_t size, const char *path, int quick) {
    (void) c;
    (void) list;
    (void) size;
    (void) path;
    (void) quick;
    cec_record("detect_adapters", 0);
    return 0;
}

int libcec_open(libcec_connection_t c, const char *port, uint32_t timeout) {
    (void) c;
    (void) timeout;
    cec_record("open", port != NULL && strcmp(port, CEC_AOCEC_VIRTUAL_COM) == 0);
    pthread_mutex_lock(&cec_lock);
    cec_is_open = fake_cec_open_ok;
    pthread_mutex_unlock(&cec_lock);
    return fake_cec_open_ok;
}

void libcec_close(libcec_connection_t c) {
    (void) c;
    cec_record("close", 0);
    pthread_mutex_lock(&cec_lock);
    cec_is_open = false;
    pthread_mutex_unlock(&cec_lock);
}

cec_logical_addresses libcec_get_logical_addresses(libcec_connection_t c) {
    (void) c;
    cec_logical_addresses a;
    memset(&a, 0, sizeof a);
    a.primary = CECDEVICE_PLAYBACKDEVICE1;
    return a;
}

int libcec_power_on_devices(libcec_connection_t c, cec_logical_address address) {
    (void) c;
    cec_record("power_on", address);
    return 1;
}

int libcec_standby_devices(libcec_connection_t c, cec_logical_address address) {
    (void) c;
    cec_record("standby", address);
    return 1;
}

int libcec_transmit(libcec_connection_t c, const cec_command *data) {
    (void) c;
    cec_record("transmit", (data->destination << 8) | data->opcode);
    return 1;
}

int libcec_set_active_source(libcec_connection_t c, cec_device_type type) {
    (void) c;
    cec_record("set_active_source", type);
    return 1;
}

int libcec_volume_up(libcec_connection_t c, int release) {
    (void) c;
    cec_record("volume_up", release);
    return 0x20;
}

int libcec_volume_down(libcec_connection_t c, int release) {
    (void) c;
    cec_record("volume_down", release);
    return 0x1f;
}

uint8_t libcec_audio_toggle_mute(libcec_connection_t c) {
    (void) c;
    cec_record("toggle_mute", 0);
    return 0x80;
}

void fake_cec_key(int keycode, unsigned duration) {
    cec_keypress k = { .keycode = (cec_user_control_code) keycode, .duration = duration };
    cec_config->callbacks->keyPress(cec_config->callbackParam, &k);
}

void fake_cec_command(int initiator, int destination, int opcode) {
    fake_cec_command_data(initiator, destination, opcode, NULL, 0);
}

void fake_cec_command_data(int initiator, int destination, int opcode, const unsigned char *data, int size) {
    cec_command cmd;
    memset(&cmd, 0, sizeof cmd);
    cmd.initiator = (cec_logical_address) initiator;
    cmd.destination = (cec_logical_address) destination;
    cmd.opcode = (cec_opcode) opcode;
    cmd.opcode_set = 1;
    if (size > 0) memcpy(cmd.parameters.data, data, (size_t) size);
    cmd.parameters.size = (uint8_t) size;
    cec_config->callbacks->commandReceived(cec_config->callbackParam, &cmd);
}

// flutter-pi's flutterpi pointer passed to plugin init.
struct flutterpi *fake_flutterpi(void) {
    return FAKE_FP;
}

// The libcec_configuration the plugin passed to libcec_initialise (cast to libcec_configuration *).
void *fake_cec_config_ptr(void) {
    return cec_config;
}

// Response handles for messages the plugins send expecting a reply (none of the Moonfin plugins does).
FlutterPlatformMessageResponseHandle *
flutterpi_create_platform_message_response_handle(struct flutterpi *fp, FlutterDataCallback data_callback, void *userdata) {
    (void) fp;
    (void) data_callback;
    (void) userdata;
    return (FlutterPlatformMessageResponseHandle *) 0x7;
}

void flutterpi_release_platform_message_response_handle(struct flutterpi *fp, FlutterPlatformMessageResponseHandle *handle) {
    (void) fp;
    (void) handle;
}
