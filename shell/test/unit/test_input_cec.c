// SPDX-License-Identifier: MIT
//
// Unit test of the shell's key path in the build container: shell/plugin/input_plugin.c with the
// real key map (shell/keymap/keymap.conf), shell/plugin/cec_plugin.c against a fake libcec, and flutter-pi's
// moonfin_key_hook.c (patch 0007) unchanged.
//
//   1. Every key of the UR02 remote (expected_keys.tsv) through the key map: what the app or CEC gets.
//   2. Power, volume and mute: the libcec calls each makes, short and long presses, IR vs Bluetooth, volume repeat.
//   3. Key repeat for held keys (libinput sends none).
//   4. HDMI-CEC keys as libcec's keyPress callback delivers them (press duration 0, release with a duration, the
//      TV's own repeats, a new key while one is held, unmapped codes), translated into the same key messages; the
//      TV's power/volume codes do nothing; TV standby and routing become events; the app methods; the libcec
//      configuration (no automatic power or source changes).
//   5. CEC closed: the keys routed to CEC pass to the app instead.
//
// The CEC sequences are synthesized from the CEC 1.4 messages a TV sends (<User Control Pressed> 0x44 with the
// UI command, <User Control Released> 0x45) as libcec 8 reports them; no CEC traffic was recorded on the box.
//
//   test_input_cec <keys-table.txt> <expected_keys.tsv> <keymap.conf> <key log path>

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libcec/cecc.h>

#include "fakes.h"
#include "flutter-pi.h"
#include "moonfin_key_hook.h"

#define CEC_CH "moonfin/cec"
#define CEC_EV "moonfin/cec/events"

static const struct {
    const char *name;
    int code;
} evdev_names[] = {
    { "KEY_UP", 103 },          { "KEY_DOWN", 108 },     { "KEY_LEFT", 105 },       { "KEY_RIGHT", 106 },
    { "KEY_SELECT", 353 },      { "KEY_ENTER", 28 },     { "KEY_BACK", 158 },       { "KEY_HOMEPAGE", 172 },
    { "KEY_HOME", 102 },        { "KEY_MENU", 139 },     { "KEY_BACKSPACE", 14 },   { "KEY_PLAYPAUSE", 164 },
    { "KEY_PREVIOUSSONG", 165 }, { "KEY_NEXTSONG", 163 }, { "KEY_PAGEUP", 104 },     { "KEY_PAGEDOWN", 109 },
    { "KEY_RED", 398 },         { "KEY_GREEN", 399 },    { "KEY_VOLUMEUP", 115 },   { "KEY_VOLUMEDOWN", 114 },
    { "KEY_MUTE", 113 },        { "KEY_SEARCH", 217 },   { "KEY_POWER", 116 },      { "KEY_INFO", 358 },
};

static int code_of(const char *name) {
    for (size_t i = 0; i < sizeof evdev_names / sizeof evdev_names[0]; i++) {
        if (strcmp(evdev_names[i].name, name) == 0) return evdev_names[i].code;
    }
    return -1;
}

// One libinput key edge through the hook, as user_input.c does. Returns true if dropped.
static bool key_edge(const char *device, uint32_t code, uint32_t keysym, bool down, int64_t *logical) {
    struct moonfin_key_event ev = {
        .device = device,
        .evdev_code = code,
        .keysym = keysym,
        .is_down = down,
        .time_usec = fake_now_ms() * 1000u,
    };
    int64_t l = 0;
    bool drop = moonfin_key_hook_filter(&ev, &l);
    if (logical) *logical = l;
    return drop;
}

// Runs platform tasks for ms milliseconds (the event loop while a key is held).
static void pump(int ms) {
    uint64_t end = fake_now_ms() + (uint64_t) ms;
    while (fake_now_ms() < end) {
        fake_run_tasks();
        fake_sleep_ms(2);
    }
    fake_run_tasks();
}

static int count_cec_events(const char *needle) {
    int n = 0;
    for (int k = 0; k < fake_sent_count(); k++) {
        struct fake_sent_message m;
        if (!fake_sent_get(k, &m) || strcmp(m.channel, CEC_EV) != 0) continue;
        struct platch_obj o;
        if (fake_decode_response(m.data, m.size, &o) != 0) continue;
        if (o.success && o.std_result.type == kStdString && strstr(o.std_result.string_value, needle)) n++;
        fake_free_response(&o);
    }
    return n;
}

static bool call_bool(const char *method, struct std_value *arg) {
    struct platch_obj r;
    long n = fake_call(CEC_CH, method, arg, &r);
    bool v = n > 0 && r.success && STDVALUE_IS_BOOL(r.std_result) && STDVALUE_AS_BOOL(r.std_result);
    if (n > 0) fake_free_response(&r);
    return v;
}

// --------------------------------------------------------------------------------------------------------------
// 1. replay against expected_keys.tsv

struct expected {
    char source[4], key[32], outcome[8], value[32];
};

static int load_expected(const char *path, struct expected *out, int max) {
    FILE *f = fopen(path, "r");
    if (f == NULL) return -1;
    char line[512];
    int n = 0;
    while (fgets(line, sizeof line, f) && n < max) {
        if (line[0] == '#' || line[0] == '\n') continue;
        if (sscanf(line, "%3[^\t]\t%31[^\t]\t%7[^\t]\t%31[^\t]", out[n].source, out[n].key, out[n].outcome, out[n].value) == 4) n++;
    }
    fclose(f);
    return n;
}

static const char *cec_calls_summary(char *buf, size_t size) {
    size_t o = 0;
    buf[0] = 0;
    for (int i = 0; i < fake_cec_call_count() && o + 40 < size; i++) {
        struct fake_cec_call c;
        fake_cec_call_get(i, &c);
        o += (size_t) snprintf(buf + o, size - o, "%s%s(%d)", i ? " " : "", c.name, c.arg);
    }
    return buf;
}

// Waits for the CEC worker to make n calls.
static void wait_cec_calls(int n, int timeout_ms) {
    uint64_t end = fake_now_ms() + (uint64_t) timeout_ms;
    while (fake_cec_call_count() < n && fake_now_ms() < end) fake_sleep_ms(2);
}

static void test_keys(const char *expected_path) {
    struct expected exp[64];
    int n_exp = load_expected(expected_path, exp, 64);
    CHECK(n_exp > 40, "expected_keys.tsv: %d rows", n_exp);
    int rows = 0, matched = 0;
    for (int i = 0; i < n_exp; i++) {
        const struct expected *e = &exp[i];
        const char *src = e->source, *name = e->key;
        rows++;
        const char *device = strcmp(src, "BT") == 0 ? "UR02 Keyboard" : "meson-ir";
        int evdev = code_of(name);
        CHECK(evdev > 0, "%s is a known key", name);
        fake_cec_calls_clear();
        fake_key_clear();
        int64_t logical = 0;
        bool dropped_down = key_edge(device, evdev, 0, true, &logical);
        int64_t logical_up = 0;
        bool dropped_up = key_edge(device, evdev, 0, false, &logical_up);
        if (strcmp(e->outcome, "key") == 0) {
            unsigned long long want = strtoull(e->value, NULL, 16);
            // 0: the shell leaves the key to the framework's own table.
            unsigned long long got = logical != 0 ? (unsigned long long) logical : want;
            CHECK(!dropped_down && !dropped_up, "%s %s reaches the app", src, name);
            CHECK(got == want, "%s %s -> logical 0x%llx, want 0x%llx", src, name, got, want);
            CHECK(logical == logical_up, "%s %s: same logical key on release", src, name);
            if (!dropped_down && got == want) matched++;
        } else {
            CHECK(dropped_down && dropped_up, "%s %s is taken by CEC, not the app", src, name);
            const char *want = e->value;
            char sum[512];
            if (strcmp(want, "sleep") == 0) {
                // Stop playback, TV standby, sleep; then awake again: TV on, active source.
                wait_cec_calls(3, 1000);
                fake_sleep_ms(350);  // past the time in which a second sleep is dropped
                fake_run_tasks();
                CHECK(fake_cec_count_named("standby") == 1 && fake_cec_count_named("power_on") == 1 &&
                          fake_cec_count_named("set_active_source") == 1 && fake_cec_count_named("transmit") == 0,
                      "%s %s -> sleep and wake: %s", src, name, cec_calls_summary(sum, sizeof sum));
                CHECK(fake_key_count() == 2, "%s %s sends the player one Stop key (%d)", src, name, fake_key_count());
                fake_key_clear();
            } else {
                wait_cec_calls(1, 1000);
                CHECK(fake_cec_count_named(want) == 1 && fake_cec_call_count() == 1, "%s %s -> %s: %s", src, name, want,
                      cec_calls_summary(sum, sizeof sum));
            }
            if (dropped_down) matched++;
        }
        CHECK(fake_key_count() == 0, "no key message besides the hook's own path (%d)", fake_key_count());
    }
    CHECK(rows == 44, "table rows: %d (22 Bluetooth + 22 IR)", rows);
    PASS("replay: %d/%d recorded UR02 keys (Bluetooth and IR) map to the keys and CEC actions in expected_keys.tsv",
         matched, rows);
}

// --------------------------------------------------------------------------------------------------------------
// 2. Power, volume and mute timing

static void test_power_volume(void) {
    char sum[512];
    // Power pressed twice quickly (a repeating key, or the press that woke the box): one sleep, never a second.
    fake_sleep_ms(350);
    fake_cec_calls_clear();
    for (int i = 0; i < 2; i++) {
        key_edge("UR02 Keyboard", 116, 0x1008ff2a, true, NULL);
        key_edge("UR02 Keyboard", 116, 0x1008ff2a, false, NULL);
    }
    wait_cec_calls(3, 1000);
    fake_sleep_ms(100);
    CHECK(fake_cec_count_named("standby") == 1 && fake_cec_count_named("power_on") == 1,
          "two presses -> one sleep: %s", cec_calls_summary(sum, sizeof sum));
    fake_sleep_ms(350);
    fake_run_tasks();
    fake_key_clear();

    // Volume up held 900 ms: one step at once, then every 200 ms after 500 ms (500, 700, 900 ms) -> 3 or 4 steps.
    fake_cec_calls_clear();
    key_edge("UR02 Keyboard", 115, 0x1008ff13, true, NULL);
    fake_sleep_ms(900);
    key_edge("UR02 Keyboard", 115, 0x1008ff13, false, NULL);
    fake_sleep_ms(100);
    int steps = fake_cec_count_named("volume_up");
    fake_sleep_ms(500);
    CHECK(steps >= 3 && steps <= 4, "volume up held 900 ms -> %d steps (3 or 4)", steps);
    CHECK(fake_cec_count_named("volume_up") == steps, "no step after the release (%d)", fake_cec_count_named("volume_up"));
    // Volume down tapped: exactly one step.
    fake_cec_calls_clear();
    key_edge("meson-ir", 114, 0x1008ff11, true, NULL);
    key_edge("meson-ir", 114, 0x1008ff11, false, NULL);
    fake_sleep_ms(700);
    CHECK(fake_cec_count_named("volume_down") == 1, "volume down tapped -> 1 step (%d)", fake_cec_count_named("volume_down"));
    PASS("Power: one sleep for a repeated press; volume repeats while held");
}

// --------------------------------------------------------------------------------------------------------------
// 3. Key repeat (MOONFIN_KEY_REPEAT=200,40 and MOONFIN_KEY_REPEAT_MAX_MS=1000 in this test)

static void test_repeat(void) {
    // Arrow down held 420 ms: down at 0, repeats at 200, 240, ... 400 (5 or 6), then the release from user_input.c
    // (which the test does not model: only the hook's own messages are counted).
    fake_key_clear();
    pump(10);
    key_edge("UR02 Keyboard", 108, 0xff54, true, NULL);
    pump(420);
    key_edge("UR02 Keyboard", 108, 0xff54, false, NULL);
    int n = fake_key_count();
    pump(200);
    CHECK(n >= 5 && n <= 6, "arrow down held 420 ms -> %d repeats (5 or 6)", n);
    CHECK(fake_key_count() == n, "no repeat after the release (%d)", fake_key_count());
    bool shape = true;
    uint64_t prev = 0;
    for (int i = 0; i < n; i++) {
        struct fake_key_message m;
        fake_key_get(i, &m);
        shape &= m.is_down && m.keysym == 0xff54 && m.scan_code == 108 + 8 && m.specified_logical == 0;
        if (i > 0) shape &= m.t_ms - prev >= 25 && m.t_ms - prev <= 80;
        prev = m.t_ms;
    }
    CHECK(shape, "repeats are keydown, same keysym, scan code evdev+8, about 40 ms apart");

    // A mapped key repeats with its logical id (OK = select).
    fake_key_clear();
    key_edge("UR02 Keyboard", 353, 0x1008ffa0, true, NULL);
    pump(260);
    key_edge("UR02 Keyboard", 353, 0x1008ffa0, false, NULL);
    struct fake_key_message m;
    CHECK(fake_key_count() >= 1 && fake_key_get(0, &m) && m.specified_logical == 0x10000050c,
          "held OK repeats as select (%d)", fake_key_count());

    // A second key while one is held: the first stops, the second repeats.
    fake_key_clear();
    key_edge("UR02 Keyboard", 105, 0xff51, true, NULL);
    pump(100);
    key_edge("UR02 Keyboard", 106, 0xff53, true, NULL);
    pump(300);
    key_edge("UR02 Keyboard", 106, 0xff53, false, NULL);
    key_edge("UR02 Keyboard", 105, 0xff51, false, NULL);
    bool only_right = fake_key_count() >= 2;
    for (int i = 0; i < fake_key_count(); i++) {
        fake_key_get(i, &m);
        only_right &= m.keysym == 0xff53;
    }
    CHECK(only_right, "only the last key pressed repeats (%d messages)", fake_key_count());

    // Keys that never repeat: a printable letter, a modifier, a key routed to CEC, keys from CEC.
    fake_key_clear();
    key_edge("UR02 Keyboard", 30, 0x61, true, NULL);  // 'a'
    pump(300);
    key_edge("UR02 Keyboard", 30, 0x61, false, NULL);
    key_edge("UR02 Keyboard", 42, 0xffe1, true, NULL);  // Shift_L
    pump(300);
    key_edge("UR02 Keyboard", 42, 0xffe1, false, NULL);
    CHECK(fake_key_count() == 0, "letters and modifiers do not repeat (%d)", fake_key_count());

    // A key whose release is lost stops repeating after MOONFIN_KEY_REPEAT_MAX_MS (1000).
    fake_key_clear();
    key_edge("meson-ir", 103, 0xff52, true, NULL);
    pump(1300);
    int at_max = fake_key_count();
    pump(300);
    CHECK(at_max >= 10 && at_max <= 22 && fake_key_count() == at_max,
          "held with no release: %d repeats, then none (max 1000 ms)", at_max);
    key_edge("meson-ir", 103, 0xff52, false, NULL);
    PASS("key repeat: held keys repeat after 200 ms every 40 ms as keydown messages; last key wins; letters, "
         "modifiers and lost releases do not repeat forever");

    // The release arrives while the repeat thread is posting: the main thread holds flutter-pi's event loop lock and
    // must still get through. This hung the whole interface on the box.
    fake_key_clear();
    key_edge("UR02 Keyboard", 108, 0xff54, true, NULL);
    fake_event_loop_lock(true);
    fake_sleep_ms(260);  // the first repeat is due at 200 ms and waits for the lock
    alarm(5);
    key_edge("UR02 Keyboard", 108, 0xff54, false, NULL);
    alarm(0);
    fake_event_loop_lock(false);
    pump(100);
    CHECK(fake_key_count() == 0, "a repeat posted before the release is not sent after it (%d)", fake_key_count());
    PASS("key repeat: a release during a repeat does not lock up the event loop");
}

// --------------------------------------------------------------------------------------------------------------
// 4. HDMI-CEC keys

struct cec_case {
    int code;
    const char *name;
    uint32_t evdev, keysym;
    int64_t logical;  // what the app must receive
};

static const struct cec_case cec_cases[] = {
    { CEC_USER_CONTROL_CODE_SELECT, "SELECT", 353, 0xff60, 0x10000050c },
    { CEC_USER_CONTROL_CODE_UP, "UP", 103, 0xff52, 0x100000304 },
    { CEC_USER_CONTROL_CODE_DOWN, "DOWN", 108, 0xff54, 0x100000301 },
    { CEC_USER_CONTROL_CODE_LEFT, "LEFT", 105, 0xff51, 0x100000302 },
    { CEC_USER_CONTROL_CODE_RIGHT, "RIGHT", 106, 0xff53, 0x100000303 },
    { CEC_USER_CONTROL_CODE_ROOT_MENU, "ROOT_MENU (Home)", 172, 0x1008ff18, 0x100000c04 },
    { CEC_USER_CONTROL_CODE_SETUP_MENU, "SETUP_MENU", 139, 0x1008ff65, 0x100000505 },
    { CEC_USER_CONTROL_CODE_CONTENTS_MENU, "CONTENTS_MENU (Recordings)", 395, 0, 0x100001106 },
    { CEC_USER_CONTROL_CODE_EXIT, "EXIT", 158, 0x1008ff26, 0x100000c01 },
    { CEC_USER_CONTROL_CODE_AN_RETURN, "AN_RETURN (Back)", 158, 0x1008ff26, 0x100000c01 },
    { CEC_USER_CONTROL_CODE_NUMBER0, "0", 11, 0x30, 0x30 },
    { CEC_USER_CONTROL_CODE_NUMBER9, "9", 10, 0x39, 0x39 },
    { CEC_USER_CONTROL_CODE_ENTER, "ENTER", 28, 0xff0d, 0x10000000d },
    { CEC_USER_CONTROL_CODE_CHANNEL_UP, "CHANNEL_UP", 402, 0, 0x100000d0b },
    { CEC_USER_CONTROL_CODE_CHANNEL_DOWN, "CHANNEL_DOWN", 403, 0, 0x100000d0a },
    { CEC_USER_CONTROL_CODE_DISPLAY_INFORMATION, "DISPLAY_INFORMATION", 358, 0, 0x100000d25 },
    { CEC_USER_CONTROL_CODE_PAGE_UP, "PAGE_UP", 104, 0xff55, 0x100000308 },
    { CEC_USER_CONTROL_CODE_PAGE_DOWN, "PAGE_DOWN", 109, 0xff56, 0x100000307 },
    { CEC_USER_CONTROL_CODE_PLAY, "PLAY", 207, 0x1008ff14, 0x100000d2f },
    { CEC_USER_CONTROL_CODE_STOP, "STOP", 166, 0x1008ff15, 0x100000a07 },
    { CEC_USER_CONTROL_CODE_PAUSE, "PAUSE", 201, 0x1008ff31, 0x100000d2e },
    { CEC_USER_CONTROL_CODE_REWIND, "REWIND", 168, 0x1008ff3e, 0x100000d31 },
    { CEC_USER_CONTROL_CODE_FAST_FORWARD, "FAST_FORWARD", 208, 0x1008ff97, 0x100000d2c },
    { CEC_USER_CONTROL_CODE_FORWARD, "FORWARD", 163, 0x1008ff17, 0x100000a08 },
    { CEC_USER_CONTROL_CODE_BACKWARD, "BACKWARD", 165, 0x1008ff16, 0x100000a09 },
    { CEC_USER_CONTROL_CODE_PAUSE_PLAY_FUNCTION, "PAUSE_PLAY_FUNCTION", 164, 0x1008ff14, 0x100000a05 },
    { CEC_USER_CONTROL_CODE_ELECTRONIC_PROGRAM_GUIDE, "EPG", 365, 0, 0x100000d22 },
    { CEC_USER_CONTROL_CODE_SUB_PICTURE, "SUB_PICTURE", 370, 0, 0x100000d12 },
    { CEC_USER_CONTROL_CODE_F2_RED, "F2_RED", 398, 0, 0x100000d0c },
    { CEC_USER_CONTROL_CODE_F3_GREEN, "F3_GREEN", 399, 0, 0x100000d0d },
    { CEC_USER_CONTROL_CODE_F4_YELLOW, "F4_YELLOW", 400, 0, 0x100000d0e },
    { CEC_USER_CONTROL_CODE_F1_BLUE, "F1_BLUE", 401, 0, 0x100000d0f },
};

static char wake_reason[512];

static char sleep_fails[1024], cancel_sleep[1024];

static void write_wake_reason(int reason) {
    FILE *f = fopen(wake_reason, "w");
    CHECK(f != NULL, "write %s", wake_reason);
    if (f == NULL) return;
    fprintf(f, "%d\nreg val:0x8%d\n", reason, reason);
    fclose(f);
}

static void test_cec_keys(void) {
    int ok_count = 0;
    for (size_t i = 0; i < sizeof cec_cases / sizeof cec_cases[0]; i++) {
        const struct cec_case *c = &cec_cases[i];
        fake_key_clear();
        fake_cec_key(c->code, 0);
        fake_cec_key(c->code, 140);
        fake_run_tasks();
        struct fake_key_message d, u;
        bool ok = fake_key_count() == 2 && fake_key_get(0, &d) && fake_key_get(1, &u) && d.is_down && !u.is_down &&
                  d.scan_code == c->evdev + 8 && d.keysym == c->keysym && d.specified_logical == c->logical &&
                  u.specified_logical == c->logical;
        CHECK(ok, "CEC %s (0x%02x) -> down/up logical 0x%llx scan %u keysym 0x%x; got %d messages (logical 0x%llx scan %u keysym 0x%x)",
              c->name, c->code, (unsigned long long) c->logical, c->evdev + 8, c->keysym, fake_key_count(),
              (unsigned long long) d.specified_logical, d.scan_code, d.keysym);
        if (ok) ok_count++;
    }
    PASS("CEC keys: %d/%zu user control codes -> key down/up with Moonfin's logical keys", ok_count,
         sizeof cec_cases / sizeof cec_cases[0]);

    // The TV's own repeats (another press with duration 0) become repeats; no shell repeat for CEC keys.
    fake_key_clear();
    fake_cec_key(CEC_USER_CONTROL_CODE_DOWN, 0);
    pump(300);
    fake_cec_key(CEC_USER_CONTROL_CODE_DOWN, 0);
    fake_cec_key(CEC_USER_CONTROL_CODE_DOWN, 0);
    fake_cec_key(CEC_USER_CONTROL_CODE_DOWN, 520);
    pump(300);
    struct fake_key_message m;
    int downs = 0, ups = 0;
    for (int i = 0; i < fake_key_count(); i++) {
        fake_key_get(i, &m);
        if (m.is_down) downs++;
        else ups++;
    }
    CHECK(downs == 3 && ups == 1, "TV repeats: 3 presses + release -> 3 keydowns (2 become KeyRepeatEvent) and 1 keyup (%d, %d)",
          downs, ups);

    // A new key while another is held: the held one is released first.
    fake_key_clear();
    fake_cec_key(CEC_USER_CONTROL_CODE_UP, 0);
    fake_cec_key(CEC_USER_CONTROL_CODE_LEFT, 0);
    fake_cec_key(CEC_USER_CONTROL_CODE_LEFT, 90);
    fake_run_tasks();
    struct fake_key_message k[4];
    bool order = fake_key_count() == 4;
    for (int i = 0; i < 4 && order; i++) fake_key_get(i, &k[i]);
    order = order && k[0].is_down && k[0].keysym == 0xff52 && !k[1].is_down && k[1].keysym == 0xff52 && k[2].is_down &&
            k[2].keysym == 0xff51 && !k[3].is_down && k[3].keysym == 0xff51;
    CHECK(order, "UP held, LEFT pressed -> UP down, UP up, LEFT down, LEFT up (%d messages)", fake_key_count());

    // Unmapped codes, the TV's power/volume codes and a release with no press do nothing.
    fake_key_clear();
    fake_cec_calls_clear();
    int codes[] = { CEC_USER_CONTROL_CODE_ANGLE, CEC_USER_CONTROL_CODE_POWER, CEC_USER_CONTROL_CODE_VOLUME_UP,
                    CEC_USER_CONTROL_CODE_VOLUME_DOWN, CEC_USER_CONTROL_CODE_MUTE };
    for (size_t i = 0; i < sizeof codes / sizeof codes[0]; i++) {
        fake_cec_key(codes[i], 0);
        fake_cec_key(codes[i], 100);
    }
    fake_cec_key(CEC_USER_CONTROL_CODE_SELECT, 100);  // release without press
    fake_run_tasks();
    fake_sleep_ms(100);
    CHECK(fake_key_count() == 0 && fake_cec_call_count() == 0,
          "ANGLE, POWER, VOLUME_UP/DOWN, MUTE from the TV and a lone release: no key, no CEC action (%d keys, %d calls)",
          fake_key_count(), fake_cec_call_count());
    CHECK(count_cec_events("\"mapped\":false") >= 10, "unmapped CEC keys still reported as events (%d)",
          count_cec_events("\"mapped\":false"));
    PASS("CEC: TV repeats, overlapping keys, unmapped and power/volume codes handled");

    // Routing becomes an event and changes nothing on the bus.
    fake_cec_calls_clear();
    fake_cec_command(CECDEVICE_TV, CECDEVICE_BROADCAST, CEC_OPCODE_ROUTING_CHANGE);
    fake_cec_command(CECDEVICE_PLAYBACKDEVICE2, CECDEVICE_BROADCAST, CEC_OPCODE_ACTIVE_SOURCE);
    fake_cec_command(CECDEVICE_PLAYBACKDEVICE2, CECDEVICE_BROADCAST, CEC_OPCODE_STANDBY);
    fake_sleep_ms(50);
    CHECK(count_cec_events("\"type\":\"routing\"") == 2, "routing events (%d)", count_cec_events("\"type\":\"routing\""));
    CHECK(fake_cec_call_count() == 0, "routing, or another device's standby, causes no action: %d", fake_cec_call_count());
    // The TV going to standby: the box sleeps (no standby sent back), and takes the input when it wakes.
    fake_cec_command(CECDEVICE_TV, CECDEVICE_BROADCAST, CEC_OPCODE_STANDBY);
    wait_cec_calls(2, 1000);
    fake_sleep_ms(350);
    CHECK(count_cec_events("\"type\":\"standby\"") == 1, "one standby event");
    CHECK(fake_cec_count_named("standby") == 0 && fake_cec_count_named("power_on") == 1 &&
              fake_cec_count_named("set_active_source") == 1, "TV standby -> sleep, then wake");
    fake_run_tasks();
    fake_key_clear();
    // Only somebody at the box takes the TV: infrared 2, Bluetooth 4, the power button 6. Not the TV (8), a timer (3) or
    // the network (10): the box is awake and says nothing.
    static const struct { int reason; bool takes; } wakes[] = { { 2, true }, { 8, false }, { 4, true }, { 3, false },
                                                                { 6, true }, { 10, false } };
    for (size_t i = 0; i < sizeof wakes / sizeof wakes[0]; i++) {
        write_wake_reason(wakes[i].reason);
        fake_cec_calls_clear();
        int ready = count_cec_events("\"type\":\"ready\"");
        fake_cec_command(CECDEVICE_TV, CECDEVICE_BROADCAST, CEC_OPCODE_STANDBY);
        wait_cec_calls(wakes[i].takes ? 4 : 2, 500);
        fake_sleep_ms(400);
        int want = wakes[i].takes ? 1 : 0;
        CHECK(fake_cec_count_named("power_on") == want && fake_cec_count_named("set_active_source") == want &&
                  count_cec_events("\"type\":\"ready\"") == ready + 1,
              "wake reason %d -> %s: %d power_on, %d set_active_source", wakes[i].reason, want ? "takes the TV" : "silent",
              fake_cec_count_named("power_on"), fake_cec_count_named("set_active_source"));
        fake_run_tasks();
        fake_key_clear();
    }
    write_wake_reason(4);
    PASS("a wake by the remote takes the TV, a wake by the TV, a timer or the network does not");
    // The kernel calls the sleep off: the adapter opens again at once, and the old wake reason counts for nothing.
    FILE *flag = fopen(cancel_sleep, "w");
    CHECK(flag != NULL, "write %s", cancel_sleep);
    if (flag != NULL) fclose(flag);
    fake_cec_calls_clear();
    int ready_cancelled = count_cec_events("\"type\":\"ready\"");
    fake_cec_command(CECDEVICE_TV, CECDEVICE_BROADCAST, CEC_OPCODE_STANDBY);
    fake_sleep_ms(600);
    CHECK(fake_cec_count_named("power_on") == 0 && fake_cec_count_named("set_active_source") == 0 &&
              count_cec_events("\"type\":\"ready\"") == ready_cancelled + 1,
          "cancelled sleep: %d power_on, %d set_active_source, %d ready", fake_cec_count_named("power_on"),
          fake_cec_count_named("set_active_source"), count_cec_events("\"type\":\"ready\"") - ready_cancelled);
    remove(cancel_sleep);
    fake_sleep_ms(400);
    fake_run_tasks();
    fake_key_clear();
    PASS("a sleep the kernel called off opens the adapter again and leaves the TV alone");
    // The TV selects the box while it is still closing down for the TV's standby: it stays awake, and libcec answers. The
    // route of a receiver, or another address, is no such selection.
    static const struct {
        int from, opcode, size;
        unsigned char data[4];
        bool stays;
    } routes[] = {
        {CECDEVICE_TV, CEC_OPCODE_SET_STREAM_PATH, 2, {0x21, 0x00}, true},
        {CECDEVICE_TV, CEC_OPCODE_ROUTING_CHANGE, 4, {0x00, 0x00, 0x21, 0x00}, true},
        {CECDEVICE_TV, CEC_OPCODE_SET_STREAM_PATH, 2, {0x10, 0x00}, false},
        {CECDEVICE_AUDIOSYSTEM, CEC_OPCODE_ROUTING_CHANGE, 4, {0x22, 0x00, 0x21, 0x00}, false},
    };
    for (size_t i = 0; i < sizeof routes / sizeof routes[0]; i++) {
        fake_cec_calls_clear();
        int ready = count_cec_events("\"type\":\"ready\"");
        fake_cec_command(CECDEVICE_TV, CECDEVICE_BROADCAST, CEC_OPCODE_STANDBY);
        fake_sleep_ms(10);
        fake_cec_command_data(routes[i].from, CECDEVICE_BROADCAST, routes[i].opcode, routes[i].data, routes[i].size);
        fake_sleep_ms(800);
        CHECK(count_cec_events("\"type\":\"ready\"") == ready + (routes[i].stays ? 0 : 1),
              "selection %zu while closing down -> %s", i, routes[i].stays ? "stays awake" : "sleeps");
        fake_run_tasks();
        fake_key_clear();
    }
    PASS("the TV selecting the box while it closes down keeps it awake, a receiver's route does not");
    // Power pressed while the box is still closing down for that: it stays awake (the adapter is never closed), and the
    // TV comes back on.
    fake_cec_calls_clear();
    int ready_before = count_cec_events("\"type\":\"ready\"");
    fake_cec_command(CECDEVICE_TV, CECDEVICE_BROADCAST, CEC_OPCODE_STANDBY);
    fake_sleep_ms(10);
    for (int i = 0; i < 2; i++) {
        key_edge("UR02 Keyboard", 116, 0x1008ff2a, true, NULL);
        key_edge("UR02 Keyboard", 116, 0x1008ff2a, false, NULL);
    }
    wait_cec_calls(2, 1000);
    fake_sleep_ms(350);
    CHECK(fake_cec_count_named("standby") == 0 && fake_cec_count_named("power_on") == 1 &&
              fake_cec_count_named("set_active_source") == 1 && count_cec_events("\"type\":\"ready\"") == ready_before,
          "TV standby, then Power -> stays on, TV on again");
    fake_run_tasks();
    fake_key_clear();

    // App methods.
    char sum[512];
    fake_cec_calls_clear();
    CHECK(call_bool("activateSource", NULL), "activateSource");
    wait_cec_calls(2, 1000);
    CHECK(fake_cec_count_named("power_on") == 1 && fake_cec_count_named("transmit") == 0 &&
              fake_cec_count_named("set_active_source") == 1, "activateSource: %s",
          cec_calls_summary(sum, sizeof sum));
    fake_cec_calls_clear();
    CHECK(call_bool("standby", NULL), "standby");
    wait_cec_calls(2, 1000);
    CHECK(fake_cec_count_named("standby") == 1, "standby (TV only): %s", cec_calls_summary(sum, sizeof sum));
    fake_cec_calls_clear();
    CHECK(call_bool("volumeUp", NULL) && call_bool("toggleMute", NULL), "volumeUp, toggleMute");
    fake_sleep_ms(700);
    CHECK(fake_cec_count_named("volume_up") == 1 && fake_cec_count_named("toggle_mute") == 1,
          "app volumeUp is one step, toggleMute one call: %s", cec_calls_summary(sum, sizeof sum));
    // injectKey (test mode) goes through the same handler as libcec's callback.
    fake_key_clear();
    struct std_value ik_keys[2] = { STDSTRING("code"), STDSTRING("down") };
    struct std_value ik_vals[2] = { STDINT32(CEC_USER_CONTROL_CODE_SELECT), STDBOOL(true) };
    struct std_value ik = { .type = kStdMap, .size = 2, .keys = ik_keys, .values = ik_vals };
    CHECK(call_bool("injectKey", &ik), "injectKey down");
    ik_vals[1] = STDBOOL(false);
    CHECK(call_bool("injectKey", &ik), "injectKey up");
    fake_run_tasks();
    CHECK(fake_key_count() == 2, "injectKey -> 2 key messages (%d)", fake_key_count());
    struct platch_obj r;
    long n = fake_call(CEC_CH, "getState", NULL, &r);
    bool st_ok = n > 0 && r.success && r.std_result.type == kStdString &&
                 strstr(r.std_result.string_value, "\"open\":true") &&
                 strstr(r.std_result.string_value, "\"port\":\"AOCEC\"") &&
                 strstr(r.std_result.string_value, "\"physicalAddress\":\"2100\"");
    CHECK(st_ok, "getState: open on AOCEC at 2100: %s", n > 0 && r.std_result.type == kStdString ? r.std_result.string_value : "?");
    if (n > 0) fake_free_response(&r);
    PASS("TV standby sleeps the box, routing does nothing; app methods activateSource, standby, volumeUp, toggleMute, "
         "injectKey, getState");
}

static void test_cec_config(void) {
    const libcec_configuration *c = fake_cec_config_ptr();
    CHECK(c != NULL, "libcec configured");
    if (c == NULL) return;
    bool wake_empty = true, off_empty = true;
    for (int i = 0; i < 16; i++) {
        wake_empty &= c->wakeDevices.addresses[i] == 0;
        off_empty &= c->powerOffDevices.addresses[i] == 0;
    }
    CHECK(c->iPhysicalAddress == 0x2100, "physical address 0x%04x", c->iPhysicalAddress);
    CHECK(c->deviceTypes.types[0] == CEC_DEVICE_TYPE_PLAYBACK_DEVICE, "playback device");
    CHECK(c->bActivateSource == 0 && c->bPowerOffOnStandby == 0 && c->bAutoWakeAVR == 0,
          "no automatic source or power changes (activate %d, power off on standby %d, auto wake AVR %d)",
          c->bActivateSource, c->bPowerOffOnStandby, c->bAutoWakeAVR);
    CHECK(wake_empty && off_empty, "wake and power-off device lists empty");
    CHECK(strcmp(c->strDeviceName, "CoreELEC") == 0, "OSD name %s", c->strDeviceName);
    CHECK(c->comboKey == CEC_USER_CONTROL_CODE_UNKNOWN, "no combo key (STOP stays a key)");
    PASS("libcec configuration: playback device at 2100, no wake/standby lists, no activate on open");
}

// --------------------------------------------------------------------------------------------------------------

int main(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr, "usage: %s <expected_keys.tsv> <keymap.conf> <key log> <scratch folder>\n", argv[0]);
        return 2;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    unlink(argv[3]);
    setenv("MOONFIN_KEYMAP", argv[2], 1);
    setenv("MOONFIN_KEYLOG", argv[3], 1);
    // The TV sleeps (no EDID) and the address comes from the last time it was on.
    static char edid[512], kept[512];
    snprintf(edid, sizeof edid, "%s/edid", argv[4]);
    snprintf(kept, sizeof kept, "%s/cec-address", argv[4]);
    unlink(edid);
    FILE *af = fopen(kept, "w");
    CHECK(af != NULL, "write %s", kept);
    if (af == NULL) return 1;
    fputs("2100\n", af);
    fclose(af);
    setenv("MOONFIN_CEC_EDID", edid, 1);
    snprintf(wake_reason, sizeof wake_reason, "%s/suspend_reason", argv[4]);
    write_wake_reason(4);
    setenv("MOONFIN_CEC_WAKE_REASON", wake_reason, 1);
    setenv("MOONFIN_DATA_DIR", argv[4], 1);
    setenv("MOONFIN_KEY_REPEAT", "200,40", 1);
    setenv("MOONFIN_KEY_REPEAT_MAX_MS", "1000", 1);
    snprintf(sleep_fails, sizeof sleep_fails, "%s/suspend_fails", argv[4]);
    snprintf(cancel_sleep, sizeof cancel_sleep, "%s/cancel_sleep", argv[4]);
    remove(cancel_sleep);
    FILE *fails = fopen(sleep_fails, "w");
    CHECK(fails != NULL, "write %s", sleep_fails);
    if (fails != NULL) {
        fputs("0\n", fails);
        fclose(fails);
    }
    setenv("MOONFIN_CEC_SLEEP_FAILS", sleep_fails, 1);
    setenv("CANCEL_SLEEP", cancel_sleep, 1);
    char wake_file[512], wake_by[4] = "";
    snprintf(wake_file, sizeof wake_file, "%s/wake_tv_only", argv[4]);
    FILE *wf = fopen(wake_file, "w");
    if (wf != NULL) {
        fputs("0\n", wf);
        fclose(wf);
    }
    setenv("MOONFIN_CEC_WAKE_FILE", wake_file, 1);
    // "sleeps", or adds one to the count of sleeps that were called off
    setenv("MOONFIN_CEC_SLEEP_COMMAND",
           "[ ! -e \"$CANCEL_SLEEP\" ] || echo $(($(cat \"$MOONFIN_CEC_SLEEP_FAILS\") + 1)) > \"$MOONFIN_CEC_SLEEP_FAILS\"", 1);
    setenv("MOONFIN_CEC_TEST", "1", 1);
    unsetenv("MOONFIN_CEC");
    unsetenv("MOONFIN_CEC_PHYS");
    unsetenv("MOONFIN_CEC_ACTIVATE_ON_START");

    const struct flutterpi_plugin_v2 *cec = fake_find_plugin("moonfin cec");
    const struct flutterpi_plugin_v2 *input = fake_find_plugin("moonfin input");
    CHECK(cec != NULL && input != NULL, "plugins registered");
    if (cec == NULL || input == NULL) return 1;
    void *cec_ud = NULL, *input_ud = NULL;
    CHECK(cec->init(fake_flutterpi(), &cec_ud) == PLUGIN_INIT_RESULT_INITIALIZED, "cec init");
    CHECK(input->init(fake_flutterpi(), &input_ud) == PLUGIN_INIT_RESULT_INITIALIZED, "input init");
    struct platch_obj r;
    if (fake_call(CEC_EV, "listen", NULL, &r) > 0) fake_free_response(&r);
    CHECK(fake_cec_wait_open(2000), "CEC adapter opened by the worker");
    fake_sleep_ms(20);
    char sum[512];
    CHECK(fake_cec_count_named("power_on") == 0 && fake_cec_count_named("standby") == 0 &&
              fake_cec_count_named("set_active_source") == 0,
          "opening the adapter powers nothing and takes no source: %s", cec_calls_summary(sum, sizeof sum));
    if ((wf = fopen(wake_file, "r")) != NULL) {
        if (fgets(wake_by, sizeof wake_by, wf) == NULL) wake_by[0] = 0;
        fclose(wf);
    }
    CHECK(wake_by[0] == '1', "only the TV may wake the box: '%s'", wake_by);
    CHECK(count_cec_events("\"type\":\"ready\"") >= 1, "ready event (sent on open, or replayed to the listener)");
    // A second listener (cancel + listen) gets the ready event again.
    int ready_before = count_cec_events("\"type\":\"ready\"");
    if (fake_call(CEC_EV, "cancel", NULL, &r) > 0) fake_free_response(&r);
    if (fake_call(CEC_EV, "listen", NULL, &r) > 0) fake_free_response(&r);
    CHECK(count_cec_events("\"type\":\"ready\"") == ready_before + 1, "ready replayed to a new listener");
    test_cec_config();

    test_keys(argv[1]);
    test_power_volume();
    test_repeat();
    test_cec_keys();

    // The kernel's cec_input device is dropped while libcec owns the keys.
    CHECK(key_edge("cec_input", 103, 0xff52, true, NULL), "cec_input dropped while CEC is open");
    key_edge("cec_input", 103, 0xff52, false, NULL);

    // 5. CEC closed: deinit closes the adapter without powering anything; routed keys then pass to the app.
    fake_cec_calls_clear();
    cec->deinit(fake_flutterpi(), cec_ud);
    CHECK(fake_cec_count_named("close") == 1 && fake_cec_count_named("destroy") == 1 &&
              fake_cec_count_named("standby") == 0 && fake_cec_count_named("power_on") == 0,
          "deinit closes the adapter and powers nothing: %s", cec_calls_summary(sum, sizeof sum));
    int64_t logical = 0;
    CHECK(!key_edge("UR02 Keyboard", 115, 0x1008ff13, true, &logical), "volume up passes to the app with CEC closed");
    key_edge("UR02 Keyboard", 115, 0x1008ff13, false, NULL);
    CHECK(!key_edge("cec_input", 103, 0xff52, true, NULL), "cec_input passes with CEC closed");
    key_edge("cec_input", 103, 0xff52, false, NULL);
    PASS("CEC closed: deinit powers nothing; volume and cec_input keys pass to the app");

    // MOONFIN_CEC=0: the plugin stays off.
    setenv("MOONFIN_CEC", "0", 1);
    void *ud2 = NULL;
    CHECK(cec->init(fake_flutterpi(), &ud2) == PLUGIN_INIT_RESULT_NOT_APPLICABLE, "MOONFIN_CEC=0 -> not applicable");

    input->deinit(fake_flutterpi(), input_ud);
    FILE *lf = fopen(argv[3], "r");
    int lines = 0;
    char line[1024];
    while (lf && fgets(line, sizeof line, lf)) lines++;
    if (lf) fclose(lf);
    CHECK(lines > 100, "key log written: %d lines", lines);

    printf("%s: %d checks, %d failed\n", fake_failures ? "FAIL" : "PASS", fake_checks, fake_failures);
    return fake_failures ? 1 : 0;
}
