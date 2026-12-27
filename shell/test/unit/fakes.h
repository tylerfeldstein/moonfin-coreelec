// SPDX-License-Identifier: MIT
//
// Test doubles for the parts of flutter-pi, GL, DRM, GBM and libcec that the shell plugins (shell/plugin/*.c) call,
// so the plugins run in the build container without a display, a GPU or a CEC adapter. flutter-pi's own
// platformchannel.c (the codec) and the patched moonfin_key_hook.c are linked in unchanged.
//
// The "platform thread" is the test's main thread: flutterpi_post_platform_task queues a task and fake_run_tasks()
// runs the queue, as flutter-pi's event loop would.

#ifndef MOONFIN_SHELL_TEST_FAKES_H
#define MOONFIN_SHELL_TEST_FAKES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <flutter_embedder.h>

#include "platformchannel.h"
#include "pluginregistry.h"

// ---- results -------------------------------------------------------------------------------------------------
extern int fake_failures;
extern int fake_checks;
#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        fake_checks++;                                                         \
        if (!(cond)) {                                                         \
            fake_failures++;                                                   \
            fprintf(stdout, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);    \
            fprintf(stdout, __VA_ARGS__);                                      \
            fprintf(stdout, "\n");                                             \
        }                                                                      \
    } while (0)
#define PASS(...)                       \
    do {                                \
        fprintf(stdout, "ok   ");       \
        fprintf(stdout, __VA_ARGS__);   \
        fprintf(stdout, "\n");          \
    } while (0)

// ---- plugins and channels ------------------------------------------------------------------------------------
// The plugins registered by FLUTTERPI_PLUGIN (constructors run before main).
const struct flutterpi_plugin_v2 *fake_find_plugin(const char *name);

// Receivers set with plugin_registry_set_receiver_v2_locked.
platform_message_callback_v2_t fake_receiver(const char *channel, void **userdata_out);

// Sends a StandardMethodCodec call to a channel's receiver and decodes the response into *response_out (caller
// frees with platch_free_obj). Returns the response size (0 = the empty "not implemented" response), or -1 if
// there was no receiver, no response or the response could not be decoded.
long fake_call(const char *channel, const char *method, struct std_value *arg, struct platch_obj *response_out);

// Sends raw bytes (for malformed-message tests); same return as fake_call.
long fake_call_raw(const char *channel, const uint8_t *bytes, size_t size, struct platch_obj *response_out);

struct flutterpi *fake_flutterpi(void);

// Decodes a StandardMethodCodec response or event envelope (see fakes.c for why not platch_decode); free the result
// with fake_free_response.
int fake_decode_response(const uint8_t *buf, size_t size, struct platch_obj *out);
void fake_free_response(struct platch_obj *o);

// Messages the plugins sent to Dart (events), in order. Thread-safe.
struct fake_sent_message {
    char channel[64];
    uint8_t *data;
    size_t size;
};
int fake_sent_count(void);
// Copies message i (0-based) and returns true when it exists.
bool fake_sent_get(int i, struct fake_sent_message *out);
void fake_sent_clear(void);
// Waits up to timeout_ms for at least n messages on channel. Returns the count seen.
int fake_wait_sent(const char *channel, int n, int timeout_ms);

// ---- platform tasks --------------------------------------------------------------------------------------------
void fake_event_loop_lock(bool lock);  // what flutter-pi's main thread holds while it handles input
int fake_run_tasks(void);  // runs queued tasks on the calling thread, returns how many ran

// ---- display ---------------------------------------------------------------------------------------------------
extern int fake_drm_fd;                                   // what gbm_device_get_fd returns
extern int fake_mode_w, fake_mode_h;                      // flutterpi_get_output_mode
extern double fake_mode_hz;
extern int fake_crtc_w, fake_crtc_h, fake_crtc_hz;        // the live CRTC mode drmModeGetCrtc reports (0 = invalid)
extern const char *fake_bundle_path;

// ---- textures and GL -------------------------------------------------------------------------------------------
struct fake_texture_frame_record {
    int width, height;
    uint8_t first_pixel[4];
    uint8_t probe_pixel[4];  // pixel at (fake_probe_x, fake_probe_y) of the uploaded image
};
extern int fake_probe_x, fake_probe_y;
extern bool fake_egl_has_context;
int fake_texture_count(void);                      // textures created
int fake_frames_pushed(void);                      // unresolved frames pushed
int fake_frames_destroyed_unresolved(void);        // frames replaced before they were resolved
// Resolves the newest pending frame as the raster thread would. Returns 0 and fills *rec, or -1 if none pending.
int fake_resolve_pending(struct fake_texture_frame_record *rec);
int fake_gl_textures_alive(void);                  // glGenTextures minus glDeleteTextures
// Destroys the frame resolved last (texture replaced), as flutter-pi does when Flutter drops it.
void fake_destroy_resolved(void);

// ---- keys ------------------------------------------------------------------------------------------------------
struct fake_key_message {
    uint32_t keysym, scan_code;
    bool is_down;
    int64_t specified_logical;
    uint64_t t_ms;
};
int fake_key_count(void);
bool fake_key_get(int i, struct fake_key_message *out);
void fake_key_clear(void);

// ---- libcec ----------------------------------------------------------------------------------------------------
struct fake_cec_call {
    char name[32];
    int arg;
    uint64_t t_ms;
};
extern bool fake_cec_open_ok;
int fake_cec_call_count(void);
bool fake_cec_call_get(int i, struct fake_cec_call *out);
void fake_cec_calls_clear(void);
int fake_cec_count_named(const char *name);
// Sends a CEC key as libcec's keyPress callback would (duration 0 = pressed, > 0 = released).
void fake_cec_key(int keycode, unsigned duration);
// Sends a received CEC command to the commandReceived callback.
void fake_cec_command(int initiator, int destination, int opcode);
void fake_cec_command_data(int initiator, int destination, int opcode, const unsigned char *data, int size);
bool fake_cec_wait_open(int timeout_ms);
void *fake_cec_config_ptr(void);  // the libcec_configuration given to libcec_initialise

uint64_t fake_now_ms(void);
void fake_sleep_ms(int ms);

#endif
