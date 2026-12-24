// SPDX-License-Identifier: MIT
//
// Unit test of shell/plugin/aml_player_plugin.c in the build container: the method channel
// "moonfin/aml_player" (StandardMethodCodec decode, argument checks, std_value -> JSON for headers and options, the
// MAML_* return codes), the event channel "moonfin/aml_player/events" (listen / cancel, events forwarded unchanged,
// subtitle_bitmap rewritten to a texture id, buffers premultiplied and freed), getState merging, dispose, and a
// missing library. The player is the stub libmoonfin_aml.so (shell/test/stub_player) built from
// player/include/moonfin_aml.h and loaded with dlopen exactly as on the box; flutter-pi's own platformchannel.c is
// the codec. Run by shell/test/unit/run.sh.
//
//   test_aml_player <stub libmoonfin_aml.so> <stub log path>

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fakes.h"
#include "flutter-pi.h"

#define CH "moonfin/aml_player"
#define EV "moonfin/aml_player/events"

static const char *stub_log_path;

// Calls a method and returns its int result, or INT64_MIN on an error response (code copied to err).
static int64_t call_int(const char *method, struct std_value *arg, char *err, size_t err_size) {
    struct platch_obj r;
    long n = fake_call(CH, method, arg, &r);
    if (err) err[0] = 0;
    if (n <= 0) {
        if (err) snprintf(err, err_size, "%s", n == 0 ? "not_implemented" : "no_response");
        return INT64_MIN;
    }
    int64_t v = INT64_MIN;
    if (r.success && STDVALUE_IS_INT(r.std_result)) {
        v = STDVALUE_AS_INT(r.std_result);
    } else if (!r.success && err) {
        snprintf(err, err_size, "%s", r.error_code ? r.error_code : "?");
    }
    fake_free_response(&r);
    return v;
}

// getState as a malloc'd JSON string, or NULL.
static char *get_state(void) {
    struct platch_obj r;
    if (fake_call(CH, "getState", NULL, &r) <= 0) return NULL;
    char *s = NULL;
    if (r.success && r.std_result.type == kStdString) s = strdup(r.std_result.string_value);
    fake_free_response(&r);
    return s;
}

// The integer after "key": in json, or def.
static long long json_int(const char *json, const char *key, long long def) {
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\":", key);
    const char *p = json ? strstr(json, pat) : NULL;
    return p ? strtoll(p + strlen(pat), NULL, 10) : def;
}

// Event i on EV decoded to its JSON string (malloc'd), or NULL.
static char *event_json(int i) {
    int seen = 0;
    for (int k = 0; k < fake_sent_count(); k++) {
        struct fake_sent_message m;
        if (!fake_sent_get(k, &m) || strcmp(m.channel, EV) != 0) continue;
        if (seen++ != i) continue;
        struct platch_obj o;
        if (fake_decode_response(m.data, m.size, &o) != 0) return NULL;
        char *s = (o.success && o.std_result.type == kStdString) ? strdup(o.std_result.string_value) : NULL;
        fake_free_response(&o);
        return s;
    }
    return NULL;
}

static int count_events(void) {
    int n = 0;
    for (int k = 0; k < fake_sent_count(); k++) {
        struct fake_sent_message m;
        if (fake_sent_get(k, &m) && strcmp(m.channel, EV) == 0) n++;
    }
    return n;
}

// Finds the newest stub log line containing needle (malloc'd).
static char *stub_log_find(const char *needle) {
    FILE *f = fopen(stub_log_path, "r");
    if (f == NULL) return NULL;
    char line[2048];
    char *found = NULL;
    while (fgets(line, sizeof line, f)) {
        if (strstr(line, needle)) {
            free(found);
            found = strdup(line);
        }
    }
    fclose(f);
    return found;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s <libmoonfin_aml.so> <stub log>\n", argv[0]);
        return 2;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    stub_log_path = argv[2];
    unlink(stub_log_path);
    setenv("STUB_LOG", stub_log_path, 1);
    setenv("STUB_LOG_ARGS", "1", 1);
    setenv("MOONFIN_AML_LIB", argv[1], 1);
    unsetenv("MOONFIN_OUTPUT_SIZE");
    char err[128];

    // ---- init
    const struct flutterpi_plugin_v2 *plugin = fake_find_plugin("moonfin aml_player");
    CHECK(plugin != NULL, "plugin registered by FLUTTERPI_PLUGIN");
    if (plugin == NULL) return 1;
    void *ud = NULL;
    fake_mode_w = 3840, fake_mode_h = 2160, fake_mode_hz = 60.0;
    CHECK(plugin->init(fake_flutterpi(), &ud) == PLUGIN_INIT_RESULT_INITIALIZED, "init");
    const char *size = getenv("MOONFIN_OUTPUT_SIZE");
    CHECK(size && strcmp(size, "3840x2160") == 0, "MOONFIN_OUTPUT_SIZE=%s", size ? size : "(unset)");
    void *x;
    CHECK(fake_receiver(CH, &x) != NULL && fake_receiver(EV, &x) != NULL, "both channels have receivers");
    PASS("init: receivers on %s and %s, MOONFIN_OUTPUT_SIZE=%s", CH, EV, size ? size : "?");

    // ---- getState before any player call
    char *st = get_state();
    CHECK(st != NULL, "getState answers a string");
    CHECK(st && strstr(st, "\"playerLoaded\":true"), "player library loaded: %s", st);
    CHECK(json_int(st, "outputWidth", 0) == 3840 && json_int(st, "outputHeight", 0) == 2160, "output size %s", st);
    CHECK(json_int(st, "subtitleTextureId", 0) == -1, "no texture yet: %s", st);
    CHECK(st && !strstr(st, "\"stub\""), "no player created by getState: %s", st);
    PASS("getState before the player: %s", st);
    free(st);

    // ---- event channel: listen
    struct platch_obj r;
    long n = fake_call(EV, "listen", NULL, &r);
    CHECK(n > 0 && r.success && r.std_result.type == kStdNull, "listen answers success null");
    if (n > 0) fake_free_response(&r);

    // ---- open with headers and options as maps; the JSON the player gets is checked byte for byte
    struct std_value pass_list[2] = { STDSTRING("truehd"), STDSTRING("eac3") };
    struct std_value nested_keys[2] = { STDINT32(5), STDSTRING("k") };
    struct std_value nested_vals[2] = { STDBOOL(false), STDNULL };
    struct std_value opt_keys[8] = { STDSTRING("subtitle"), STDSTRING("autoplay"),  STDSTRING("passthrough"),
                                     STDSTRING("dv"),       STDSTRING("rate"),      STDSTRING("big"),
                                     STDSTRING("neg"),      STDSTRING("nested") };
    struct std_value opt_vals[8] = {
        STDINT32(3),
        STDBOOL(true),
        { .type = kStdList, .size = 2, .list = pass_list },
        STDSTRING("auto"),
        STDFLOAT64(-0.25),
        STDINT64(1099511627776LL),
        STDINT32(-7),
        { .type = kStdMap, .size = 2, .keys = nested_keys, .values = nested_vals },
    };
    struct std_value hdr_keys[2] = { STDSTRING("X-Emby-Token"), STDSTRING("X-Note") };
    struct std_value hdr_vals[2] = { STDSTRING("tok\"en\\1"), STDSTRING("line1\nline2\ttab\x01 caf\xc3\xa9") };
    struct std_value open_keys[4] = { STDSTRING("url"), STDSTRING("headers"), STDSTRING("startMs"), STDSTRING("options") };
    struct std_value open_vals[4] = {
        STDSTRING("http://jellyfin.test:8096/Videos/abc/stream?static=true"),
        { .type = kStdMap, .size = 2, .keys = hdr_keys, .values = hdr_vals },
        STDINT64(3723000),
        { .type = kStdMap, .size = 8, .keys = opt_keys, .values = opt_vals },
    };
    struct std_value open_arg = { .type = kStdMap, .size = 4, .keys = open_keys, .values = open_vals };
    int64_t rc = call_int("open", &open_arg, err, sizeof err);
    CHECK(rc == 0, "open -> %lld (%s)", (long long) rc, err);
    char *line = stub_log_find("\"open_args\"");
    // The stub logs each JSON text escaped once more as a JSON string.
    const char *want_headers =
        "{\\\"X-Emby-Token\\\":\\\"tok\\\\\\\"en\\\\\\\\1\\\",\\\"X-Note\\\":\\\"line1\\\\nline2\\\\ttab\\\\u0001 caf\xc3\xa9\\\"}";
    const char *want_options =
        "{\\\"subtitle\\\":3,\\\"autoplay\\\":true,\\\"passthrough\\\":[\\\"truehd\\\",\\\"eac3\\\"],\\\"dv\\\":\\\"auto\\\","
        "\\\"rate\\\":-0.25,\\\"big\\\":1099511627776,\\\"neg\\\":-7,\\\"nested\\\":{\\\"5\\\":false,\\\"k\\\":null}}";
    CHECK(line && strstr(line, "\"url\":\"http://jellyfin.test:8096/Videos/abc/stream?static=true\""), "url: %s", line);
    CHECK(line && strstr(line, want_headers), "headers JSON\n  got  %s\n  want %s", line, want_headers);
    CHECK(line && strstr(line, want_options), "options JSON\n  got  %s\n  want %s", line, want_options);
    free(line);
    line = stub_log_find("\"ev\":\"open\"");
    CHECK(line && strstr(line, "\"start_ms\":3723000"), "startMs as int64: %s", line);
    free(line);
    PASS("open: map headers and options reach maml_open as the expected JSON, startMs 3723000");

    // events of open, in order
    fake_wait_sent(EV, 6, 2000);
    const char *want_types[] = { "\"state\":\"opening\"", "\"type\":\"duration\"", "\"type\":\"tracks\"",
                                 "\"type\":\"video\"",    "\"state\":\"buffering\"", "\"state\":\"playing\"" };
    for (int i = 0; i < 6; i++) {
        char *e = event_json(i);
        CHECK(e && strstr(e, want_types[i]), "event %d: %s (want %s)", i, e, want_types[i]);
        free(e);
    }
    char *tracks = event_json(2);
    CHECK(tracks && strstr(tracks, "\"title\":\"TrueHD Atmos 7.1\""), "tracks event forwarded unchanged: %s", tracks);
    free(tracks);
    PASS("events of open forwarded in order as JSON strings (state opening, duration, tracks, video, buffering, playing)");

    // open with headers and options already JSON strings: passed through unchanged
    struct std_value open2_keys[3] = { STDSTRING("url"), STDSTRING("headers"), STDSTRING("options") };
    struct std_value open2_vals[3] = { STDSTRING("/storage/media/a b.mkv"), STDSTRING("{\"A\":\"1\"}"),
                                       STDSTRING("{\"subtitle\":3}") };
    struct std_value open2 = { .type = kStdMap, .size = 3, .keys = open2_keys, .values = open2_vals };
    rc = call_int("open", &open2, err, sizeof err);
    line = stub_log_find("\"open_args\"");
    CHECK(rc == 0 && line && strstr(line, "\"headers\":\"{\\\"A\\\":\\\"1\\\"}\"") && strstr(line, "\"url\":\"/storage/media/a b.mkv\""),
          "JSON-string headers pass unchanged, startMs defaults to 0: %s", line);
    free(line);
    line = stub_log_find("\"ev\":\"open\"");
    CHECK(line && strstr(line, "\"start_ms\":0"), "startMs default 0: %s", line);
    free(line);
    // open without a url
    struct std_value nourl_keys[1] = { STDSTRING("startMs") };
    struct std_value nourl_vals[1] = { STDINT32(0) };
    struct std_value nourl = { .type = kStdMap, .size = 1, .keys = nourl_keys, .values = nourl_vals };
    rc = call_int("open", &nourl, err, sizeof err);
    CHECK(rc == INT64_MIN && strcmp(err, "illegalargument") == 0, "open without url -> %s", err);
    PASS("open: JSON-string headers/options pass unchanged; a missing url is an illegalargument error");

    // ---- the simple calls
    struct std_value seek_keys[1] = { STDSTRING("ms") };
    struct std_value seek_vals[1] = { STDINT32(5000) };
    struct std_value seek = { .type = kStdMap, .size = 1, .keys = seek_keys, .values = seek_vals };
    CHECK(call_int("seek", &seek, err, sizeof err) == 0, "seek 5000 (%s)", err);
    line = stub_log_find("\"ev\":\"seek\"");
    CHECK(line && strstr(line, "\"ms\":5000}"), "seek reached the player: %s", line);
    free(line);
    seek_vals[0] = STDFLOAT64(5000.6);
    CHECK(call_int("seek", &seek, err, sizeof err) == 0, "seek 5000.6");
    line = stub_log_find("\"ev\":\"seek\"");
    CHECK(line && strstr(line, "\"ms\":5001}"), "a double ms is rounded: %s", line);
    free(line);
    seek_vals[0] = STDINT32(-1);
    CHECK(call_int("seek", &seek, err, sizeof err) == -1, "seek -1 answers the player's MAML_ERR_INVALID (-1)");
    CHECK(call_int("seek", NULL, err, sizeof err) == INT64_MIN && strcmp(err, "illegalargument") == 0,
          "seek without ms -> %s", err);
    seek_vals[0] = STDSTRING("5000");
    CHECK(call_int("seek", &seek, err, sizeof err) == INT64_MIN && strcmp(err, "illegalargument") == 0,
          "seek with a string -> %s", err);

    struct std_value rect_keys[4] = { STDSTRING("x"), STDSTRING("y"), STDSTRING("w"), STDSTRING("h") };
    struct std_value rect_vals[4] = { STDINT32(1120), STDINT32(360), STDINT32(1920), STDINT64(1080) };
    struct std_value rect = { .type = kStdMap, .size = 4, .keys = rect_keys, .values = rect_vals };
    CHECK(call_int("setVideoRect", &rect, err, sizeof err) == 0, "setVideoRect");
    line = stub_log_find("set_video_rect");
    CHECK(line && strstr(line, "\"x\":1120,\"y\":360,\"w\":1920,\"h\":1080"), "rect reached the player: %s", line);
    free(line);
    rect.size = 3;
    CHECK(call_int("setVideoRect", &rect, err, sizeof err) == INT64_MIN && strcmp(err, "illegalargument") == 0,
          "setVideoRect without h -> %s", err);

    struct std_value sp_keys[1] = { STDSTRING("speed") };
    struct std_value sp_vals[1] = { STDFLOAT64(1.5) };
    struct std_value sp = { .type = kStdMap, .size = 1, .keys = sp_keys, .values = sp_vals };
    CHECK(call_int("setSpeed", &sp, err, sizeof err) == 0, "setSpeed 1.5");
    line = stub_log_find("set_speed");
    CHECK(line && strstr(line, "1.500"), "speed: %s", line);
    free(line);
    sp_vals[0] = STDINT32(2);
    CHECK(call_int("setSpeed", &sp, err, sizeof err) == 0, "setSpeed with an int");
    line = stub_log_find("set_speed");
    CHECK(line && strstr(line, "2.000"), "int speed: %s", line);
    free(line);

    struct std_value ix_keys[1] = { STDSTRING("index") };
    struct std_value ix_vals[1] = { STDINT32(-1) };
    struct std_value ix = { .type = kStdMap, .size = 1, .keys = ix_keys, .values = ix_vals };
    CHECK(call_int("setSubtitleTrack", &ix, err, sizeof err) == 0, "setSubtitleTrack -1");
    line = stub_log_find("set_subtitle_track");
    CHECK(line && strstr(line, "\"index\":-1"), "subtitle off: %s", line);
    free(line);
    ix_vals[0] = STDINT32(2);
    CHECK(call_int("setAudioTrack", &ix, err, sizeof err) == 0, "setAudioTrack 2");
    struct std_value ad_keys[1] = { STDSTRING("ms") };
    struct std_value ad_vals[1] = { STDINT32(-120) };
    struct std_value ad = { .type = kStdMap, .size = 1, .keys = ad_keys, .values = ad_vals };
    CHECK(call_int("setAudioDelay", &ad, err, sizeof err) == 0, "setAudioDelay -120");
    line = stub_log_find("set_audio_delay_ms");
    CHECK(line && strstr(line, "\"ms\":-120"), "audio delay: %s", line);
    free(line);
    struct std_value uv_keys[1] = { STDSTRING("visible") };
    struct std_value uv_vals[1] = { STDINT32(1) };
    struct std_value uv = { .type = kStdMap, .size = 1, .keys = uv_keys, .values = uv_vals };
    CHECK(call_int("setUiVisible", &uv, err, sizeof err) == 0, "setUiVisible 1");
    line = stub_log_find("set_ui_visible");
    CHECK(line && strstr(line, "\"visible\":1"), "ui visible: %s", line);
    free(line);
    CHECK(call_int("pause", NULL, err, sizeof err) == 0 && call_int("play", NULL, err, sizeof err) == 0, "pause, play");
    CHECK(call_int("noSuchMethod", NULL, err, sizeof err) == INT64_MIN && strcmp(err, "not_implemented") == 0,
          "unknown method -> %s", err);
    static const uint8_t garbage[] = { 0xff, 0x00, 0x01 };
    n = fake_call_raw(CH, garbage, sizeof garbage, &r);
    CHECK(n > 0 && !r.success && r.error_code && strcmp(r.error_code, "malformed") == 0, "garbage -> malformed");
    if (n > 0) fake_free_response(&r);
    PASS("seek, setVideoRect, setSpeed, setSubtitleTrack, setAudioTrack, setAudioDelay, play, pause: arguments "
         "checked and passed, return codes answered; unknown method not implemented; garbage malformed");

    // ---- getState merges the player's state; live output size follows the CRTC
    fake_crtc_w = 3840, fake_crtc_h = 2160, fake_crtc_hz = 24;
    st = get_state();
    CHECK(st && strstr(st, "\"stub\":true") && json_int(st, "audio_delay_ms", 0) == -120 && json_int(st, "drm_fd", 0) == 42,
          "player state merged, player created on flutter-pi's DRM fd 42: %s", st);
    CHECK(st && strstr(st, "\"rect\":[1120,360,1920,1080]"), "rect in the state: %s", st);
    CHECK(st && st[strlen(st) - 1] == '}' && st[0] == '{', "one JSON object: %s", st);
    free(st);
    fake_crtc_w = 1920, fake_crtc_h = 1080, fake_crtc_hz = 24;
    st = get_state();
    CHECK(json_int(st, "outputWidth", 0) == 1920 && json_int(st, "menuOutputWidth", 0) == 3840,
          "outputWidth follows the live CRTC (1920), menuOutputWidth stays 3840: %s", st);
    free(st);
    fake_crtc_w = 0;
    PASS("getState: player state merged into one object; outputWidth/Height from the live CRTC mode");

    // ---- subtitle bitmaps: select track 3, wait for a bitmap event
    ix_vals[0] = STDINT32(3);
    CHECK(call_int("setSubtitleTrack", &ix, err, sizeof err) == 0, "setSubtitleTrack 3");
    int before = count_events();
    char *bm = NULL;
    for (int tries = 0; tries < 400 && bm == NULL; tries++) {
        fake_sleep_ms(10);
        for (int i = before; i < count_events(); i++) {
            char *e = event_json(i);
            if (e && strstr(e, "\"subtitle_bitmap\"")) {
                bm = e;
                break;
            }
            free(e);
        }
    }
    CHECK(bm != NULL, "a subtitle_bitmap event within 4 s");
    CHECK(bm && strstr(bm, "\"textureId\":1000") && !strstr(bm, "\"buffer\""),
          "buffer replaced by textureId 1000: %s", bm);
    CHECK(bm && strstr(bm, "\"width\":640,\"height\":96") && strstr(bm, "\"canvas_width\":1920"),
          "other keys unchanged: %s", bm);
    free(bm);
    CHECK(fake_texture_count() == 64, "64 textures registered (%d)", fake_texture_count());
    st = get_state();
    long long frees_before = json_int(st, "frees", -1);
    CHECK(json_int(st, "subtitleTextureId", 0) == 1000, "getState names the texture: %s", st);
    free(st);
    struct fake_texture_frame_record rec;
    fake_probe_x = 10, fake_probe_y = 10;
    int destroyed_before = fake_frames_destroyed_unresolved();
    CHECK(fake_resolve_pending(&rec) == 0, "a frame is pending");
    CHECK(rec.width == 640 && rec.height == 96, "uploaded %dx%d", rec.width, rec.height);
    CHECK(rec.first_pixel[0] == 255 && rec.first_pixel[1] == 210 && rec.first_pixel[2] == 0 && rec.first_pixel[3] == 255,
          "opaque pixel unchanged: %u %u %u %u", rec.first_pixel[0], rec.first_pixel[1], rec.first_pixel[2], rec.first_pixel[3]);
    CHECK(rec.probe_pixel[0] == 16 && rec.probe_pixel[1] == 32 && rec.probe_pixel[2] == 64 && rec.probe_pixel[3] == 128,
          "translucent (32,64,128,128) premultiplied to (16,32,64,128): got %u %u %u %u", rec.probe_pixel[0],
          rec.probe_pixel[1], rec.probe_pixel[2], rec.probe_pixel[3]);
    st = get_state();
    long long frees_after = json_int(st, "frees", -1);
    free(st);
    // +1 for the getState string freed after frees_before was read, +1 for the bitmap, + any frame replaced unresolved
    long long want = 2 + (fake_frames_destroyed_unresolved() - destroyed_before);
    CHECK(frees_after - frees_before == want, "maml_free called for the bitmap: frees %lld -> %lld (want +%lld)",
          frees_before, frees_after, want);
    PASS("subtitle_bitmap: buffer -> textureId, frame uploaded 640x96 premultiplied, buffer freed with maml_free");

    // ---- the player sends cues ahead of time: a later cue must not touch an earlier one's picture
    char want_id[32];
    int second = 0;
    long long id0 = 0, id1 = 0;
    for (int tries = 0; tries < 400 && !second; tries++) {
        fake_sleep_ms(10);
        int seen = 0;
        for (int i = before; i < count_events() && !second; i++) {
            char *e = event_json(i);
            if (e && strstr(e, "\"subtitle_bitmap\"")) {
                if (seen++ == 0) {
                    id0 = json_int(e, "textureId", -1);
                } else {
                    id1 = json_int(e, "textureId", -1);
                    second = 1;
                }
            }
            free(e);
        }
    }
    snprintf(want_id, sizeof want_id, "%lld, %lld", id0, id1);
    CHECK(second && id0 == 1000 && id1 == 1001, "two cues in a row have their own textures: %s", want_id);
    PASS("subtitle_bitmap: each cue keeps its own texture (%s)", want_id);

    // ---- stop: the clear event becomes a 1x1 transparent frame; the old GL texture is deleted once replaced
    CHECK(call_int("stop", NULL, err, sizeof err) == 0, "stop");
    fake_sleep_ms(50);
    int found_clear = 0;
    for (int i = 0; i < count_events(); i++) {
        char *e = event_json(i);
        if (e && strstr(e, "\"subtitle_bitmap\"") && strstr(e, "\"width\":0") && strstr(e, "\"textureId\":-1")) found_clear = 1;
        if (e && strstr(e, "\"reason\":\"stopped\"")) found_clear |= 2;
        free(e);
    }
    CHECK(found_clear == 3, "clear bitmap event without a picture and state ended/stopped (%d)", found_clear);
    CHECK(fake_resolve_pending(&rec) == 0 && rec.width == 1 && rec.height == 1 && rec.first_pixel[3] == 0,
          "clear frame is 1x1 transparent (%dx%d a=%u)", rec.width, rec.height, rec.first_pixel[3]);
    // the first cue's picture, which Flutter has not let go of, and this clear
    CHECK(fake_gl_textures_alive() == 2, "GL textures alive after replacement: %d", fake_gl_textures_alive());
    fake_destroy_resolved();  // destroyed off the raster thread: deferred to the next resolve
    CHECK(fake_gl_textures_alive() == 2, "deleting without a GL context is deferred: %d", fake_gl_textures_alive());
    PASS("stop: clear bitmap -> 1x1 transparent frame; GL deletes without a context are deferred");

    // ---- cancel: events are dropped and counted
    n = fake_call(EV, "cancel", NULL, &r);
    if (n > 0) fake_free_response(&r);
    int events_before = count_events();
    CHECK(call_int("pause", NULL, err, sizeof err) == 0, "pause while not listening");
    st = get_state();
    CHECK(count_events() == events_before && json_int(st, "droppedEvents", 0) >= 1, "events dropped while cancelled: %s", st);
    free(st);
    n = fake_call(EV, "listen", NULL, &r);
    if (n > 0) fake_free_response(&r);
    PASS("cancel: no events sent, droppedEvents counts them");

    // ---- dispose: the player is destroyed; the next call makes a new one
    CHECK(call_int("dispose", NULL, err, sizeof err) == 0, "dispose");
    line = stub_log_find("\"ev\":\"destroy\"");
    CHECK(line != NULL, "maml_destroy called");
    free(line);
    st = get_state();
    CHECK(st && !strstr(st, "\"stub\""), "no player after dispose: %s", st);
    free(st);
    CHECK(call_int("play", NULL, err, sizeof err) == 0, "a call after dispose creates a new player");
    st = get_state();
    CHECK(json_int(st, "opens", -1) == 0, "new player (opens 0): %s", st);
    free(st);
    PASS("dispose destroys the player; the next call creates a new one");

    // ---- deinit destroys the player; a missing library answers no_player
    plugin->deinit(fake_flutterpi(), ud);
    CHECK(fake_receiver(CH, &x) == NULL, "receivers removed on deinit");
    setenv("MOONFIN_AML_LIB", "/nonexistent/libmoonfin_aml.so", 1);
    CHECK(plugin->init(fake_flutterpi(), &ud) == PLUGIN_INIT_RESULT_INITIALIZED, "init without a library still serves");
    CHECK(call_int("play", NULL, err, sizeof err) == INT64_MIN && strcmp(err, "no_player") == 0, "play -> %s", err);
    st = get_state();
    CHECK(st && strstr(st, "\"playerLoaded\":false") && strstr(st, "/nonexistent/libmoonfin_aml.so"),
          "getState reports the dlopen error: %s", st);
    free(st);
    plugin->deinit(fake_flutterpi(), ud);
    PASS("missing libmoonfin_aml.so: calls fail with no_player, getState says why");

    printf("%s: %d checks, %d failed\n", fake_failures ? "FAIL" : "PASS", fake_checks, fake_failures);
    return fake_failures ? 1 : 0;
}
