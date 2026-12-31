// SPDX-License-Identifier: MIT
//
// cec_plugin: HDMI-CEC for the Moonfin shell, with libcec on /dev/aocec (the AOCEC adapter of CoreELEC's
// libcec 8.1.7), the same library and adapter Kodi uses. Kodi holds the adapter while it runs; this plugin opens it
// in flutter-pi instead.
//
// It behaves as Kodi does with CoreELEC's default CEC settings, except that it takes the TV only when somebody uses the
// box itself (One Touch Play). A box that starts by itself, or that the TV woke, never turns the TV on or changes its
// input. If the TV asks for this input, libcec answers. Shipped with fixes in shell/libcec.
//
//   - the TV remote's keys (CEC user control codes, sent to the active source by the TV) go into the
//     same key path as the UR02 (moonfin_key_inject, device "cec"), so the key map applies to them too;
//   - the TV going to standby puts the box to sleep (Kodi's standby_pc_on_tv_standby = Suspend). Playback is stopped
//     first, with a Stop key, so the server gets the resume point;
//   - when its own remote or power button wakes the box, the TV is woken and this box becomes the active source (Kodi's
//     wake_devices = TV and activate_source). Any other wake, and a start, does neither;
//   - Power (the UR02's red key, routed here by the key map) puts the TV in standby and the box to sleep (Kodi's
//     standby_tv_on_pc_standby). The same from Bluetooth and IR, with no long press;
//   - Volume up / down / mute go to the audio system (the AV receiver), as Kodi's volume_control: volume repeats
//     every 200 ms after 500 ms while the key is held (libinput delivers no key repeats);
//   - events to the app: the TV going to standby, this box gaining or losing the active source, keys.
//
// The box is a playback device. Its physical address (which HDMI input it is on) comes from the display's EDID. At a cold
// boot with the TV in standby there is none to read, so the last one is kept in $MOONFIN_DATA_DIR/cec-address and used
// then. With neither, libcec finds the address itself. libcec's own wake and
// standby lists stay empty and bActivateSource 0, so opening and closing the adapter never powers anything; the
// actions above name their devices. MOONFIN_CEC_ACTIVATE_ON_START=1 makes the box the active source once the
// adapter is open (Kodi's activate_source 1); moonfin-run sets it for the first start after a boot only.
//
// Environment: MOONFIN_CEC=0 (off), MOONFIN_CEC_PORT (default: detected, else "AOCEC"), MOONFIN_CEC_NAME (OSD name,
// default "CoreELEC", the name the TV already lists for this input), MOONFIN_CEC_PHYS (hex, for example 2100: a fixed
// address in place of the detected one), MOONFIN_CEC_EDID (test only: the EDID text to read),
// MOONFIN_CEC_SLEEP_WITH_TV=0 (stay awake when the TV goes off), MOONFIN_CEC_WAKE_BY_RECEIVER=1 (a receiver that is
// switched to the box wakes it too), MOONFIN_CEC_SLEEP_COMMAND (default "systemctl suspend"),
// MOONFIN_CEC_ACTIVATE_ON_START=1 (take the TV at the start too), MOONFIN_CEC_WAKE_REASON (test only: the file with the
// wake reason), MOONFIN_CEC_WAKE_FILE (test only: the driver's file for the receiver setting), MOONFIN_CEC_TEST=1
// (enables the injectKey method; a sleep is over at once), MOONFIN_CEC_LOG=1 (libcec's log to stderr).
//
// Channels: method "moonfin/cec": activateSource, standby, volumeUp, volumeDown, toggleMute, getState (JSON
// string), injectKey {code, down} (test only: feeds a user control code into the same handler libcec's key callback
// uses). Event "moonfin/cec/events": JSON strings {"type": "ready" | "closed" | "key" | "standby" | "source" | "routing" |
// "action" | "alert" ...}. Each new listener first gets the current "ready" or "closed" event again.

#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <xkbcommon/xkbcommon-keysyms.h>

#include <libcec/cecc.h>

#include "flutter-pi.h"
#include "moonfin_key_hook.h"
#include "platformchannel.h"
#include "pluginregistry.h"

#include "moonfin_shell.h"

#define METHOD_CHANNEL "moonfin/cec"
#define EVENT_CHANNEL "moonfin/cec/events"
#define LOG(...) fprintf(stderr, "[cec] " __VA_ARGS__)

#define VOLUME_REPEAT_DELAY_MS 500
#define VOLUME_REPEAT_MS 200

enum job_kind { JOB_ACTIVATE, JOB_STANDBY, JOB_VOLUME_UP, JOB_VOLUME_DOWN, JOB_MUTE, JOB_SLEEP, JOB_SLEEP_ALL, JOB_QUIT };

struct cec_plugin {
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    bool thread_started;

    libcec_connection_t conn;
    libcec_configuration config;
    ICECCallbacks callbacks;
    bool open;
    char port[256];
    char open_error[256];
    char ready_json[256];  // the last "ready" or "closed" event, sent again to each new listener
    uint16_t physical_address;  // 0: left to libcec
    bool fixed_address;         // MOONFIN_CEC_PHYS
    cec_logical_address logical_address;
    bool sleep_with_tv;
    const char *sleep_command;
    bool selected;      // the TV selected this box after it had sent its last standby
    uint64_t slept_at;  // when the last sleep ended (now_ms), to drop standby messages that crossed it
    bool activate_on_start;
    bool test_mode;
    bool log_libcec;
    bool listening;

    // job queue (worker thread)
    enum job_kind jobs[32];
    int n_jobs;

    // volume held: 0 none, else JOB_VOLUME_UP / JOB_VOLUME_DOWN
    int volume_held;
    unsigned taken;  // the actions (1 << enum) whose key is down and was taken for CEC
    struct timespec volume_next;

    // the CEC key currently held, for injecting its release
    int held_code;

    unsigned long keys_in, actions_done;
    int last_active;  // 1 active source, 0 not, -1 unknown
};

static struct cec_plugin *g_cec;

static void push_job_locked(struct cec_plugin *p, enum job_kind job);
static bool open_adapter(struct cec_plugin *p);

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000u + (uint64_t) ts.tv_nsec / 1000000u;
}

static void emit(struct cec_plugin *p, const char *json) {
    char line[512];
    snprintf(line, sizeof line, "{\"ev\":\"cec\",\"event\":%s}", json);
    moonfin_keylog(line);
    pthread_mutex_lock(&p->lock);
    bool listening = p->listening;
    pthread_mutex_unlock(&p->lock);
    if (listening) {
        platch_send_success_event_std(EVENT_CHANNEL, &STDSTRING((char *) json));
    }
}

// ---------------------------------------------------------------------------------------------------------------
// CEC user control codes -> keys. The evdev code and keysym are what a keyboard sending the same key would give;
// the logical key is used when the key map has no rule for it (device "cec").

struct cec_key {
    int code;
    uint32_t evdev;
    uint32_t keysym;
    int64_t logical;
};

static const struct cec_key cec_keys[] = {
    { CEC_USER_CONTROL_CODE_SELECT, 353, XKB_KEY_Select, 0x0010000050c },                // select
    { CEC_USER_CONTROL_CODE_UP, 103, XKB_KEY_Up, 0x00100000304 },
    { CEC_USER_CONTROL_CODE_DOWN, 108, XKB_KEY_Down, 0x00100000301 },
    { CEC_USER_CONTROL_CODE_LEFT, 105, XKB_KEY_Left, 0x00100000302 },
    { CEC_USER_CONTROL_CODE_RIGHT, 106, XKB_KEY_Right, 0x00100000303 },
    { CEC_USER_CONTROL_CODE_ROOT_MENU, 172, XKB_KEY_XF86HomePage, 0x00100000c04 },      // browserHome
    { CEC_USER_CONTROL_CODE_SETUP_MENU, 139, XKB_KEY_XF86MenuKB, 0x00100000505 },       // contextMenu
    // KEY_LIST, not KEY_CONTEXT_MENU (438): the key map sends 438 to contextMenu, and Moonfin opens Recordings on
    // tvContentsMenu (_recordingsKeys in lib/util/focus/dpad_keys.dart).
    { CEC_USER_CONTROL_CODE_CONTENTS_MENU, 395, 0, 0x00100001106 },                     // tvContentsMenu
    { CEC_USER_CONTROL_CODE_EXIT, 158, XKB_KEY_XF86Back, 0x00100000c01 },               // browserBack
    { CEC_USER_CONTROL_CODE_AN_RETURN, 158, XKB_KEY_XF86Back, 0x00100000c01 },
    { CEC_USER_CONTROL_CODE_NUMBER0, 11, XKB_KEY_0, 0x00000000030 },
    { CEC_USER_CONTROL_CODE_NUMBER1, 2, XKB_KEY_1, 0x00000000031 },
    { CEC_USER_CONTROL_CODE_NUMBER2, 3, XKB_KEY_2, 0x00000000032 },
    { CEC_USER_CONTROL_CODE_NUMBER3, 4, XKB_KEY_3, 0x00000000033 },
    { CEC_USER_CONTROL_CODE_NUMBER4, 5, XKB_KEY_4, 0x00000000034 },
    { CEC_USER_CONTROL_CODE_NUMBER5, 6, XKB_KEY_5, 0x00000000035 },
    { CEC_USER_CONTROL_CODE_NUMBER6, 7, XKB_KEY_6, 0x00000000036 },
    { CEC_USER_CONTROL_CODE_NUMBER7, 8, XKB_KEY_7, 0x00000000037 },
    { CEC_USER_CONTROL_CODE_NUMBER8, 9, XKB_KEY_8, 0x00000000038 },
    { CEC_USER_CONTROL_CODE_NUMBER9, 10, XKB_KEY_9, 0x00000000039 },
    { CEC_USER_CONTROL_CODE_ENTER, 28, XKB_KEY_Return, 0x0010000000d },
    { CEC_USER_CONTROL_CODE_CHANNEL_UP, 402, 0, 0x00100000d0b },                        // channelUp
    { CEC_USER_CONTROL_CODE_CHANNEL_DOWN, 403, 0, 0x00100000d0a },
    { CEC_USER_CONTROL_CODE_DISPLAY_INFORMATION, 358, 0, 0x00100000d25 },               // info
    { CEC_USER_CONTROL_CODE_PAGE_UP, 104, XKB_KEY_Prior, 0x00100000308 },
    { CEC_USER_CONTROL_CODE_PAGE_DOWN, 109, XKB_KEY_Next, 0x00100000307 },
    { CEC_USER_CONTROL_CODE_PLAY, 207, XKB_KEY_XF86AudioPlay, 0x00100000d2f },          // mediaPlay
    { CEC_USER_CONTROL_CODE_STOP, 166, XKB_KEY_XF86AudioStop, 0x00100000a07 },          // mediaStop
    { CEC_USER_CONTROL_CODE_PAUSE, 201, XKB_KEY_XF86AudioPause, 0x00100000d2e },        // mediaPause
    { CEC_USER_CONTROL_CODE_REWIND, 168, XKB_KEY_XF86AudioRewind, 0x00100000d31 },
    { CEC_USER_CONTROL_CODE_FAST_FORWARD, 208, XKB_KEY_XF86AudioForward, 0x00100000d2c },
    { CEC_USER_CONTROL_CODE_FORWARD, 163, XKB_KEY_XF86AudioNext, 0x00100000a08 },       // mediaTrackNext
    { CEC_USER_CONTROL_CODE_BACKWARD, 165, XKB_KEY_XF86AudioPrev, 0x00100000a09 },
    { CEC_USER_CONTROL_CODE_PLAY_FUNCTION, 207, XKB_KEY_XF86AudioPlay, 0x00100000d2f },
    { CEC_USER_CONTROL_CODE_PAUSE_PLAY_FUNCTION, 164, XKB_KEY_XF86AudioPlay, 0x00100000a05 },  // mediaPlayPause
    { CEC_USER_CONTROL_CODE_STOP_FUNCTION, 166, XKB_KEY_XF86AudioStop, 0x00100000a07 },
    { CEC_USER_CONTROL_CODE_ELECTRONIC_PROGRAM_GUIDE, 365, 0, 0x00100000d22 },          // guide
    { CEC_USER_CONTROL_CODE_SUB_PICTURE, 370, 0, 0x00100000d12 },                       // closedCaptionToggle
    { CEC_USER_CONTROL_CODE_F1_BLUE, 401, 0, 0x00100000d0f },                           // colorF3Blue
    { CEC_USER_CONTROL_CODE_F2_RED, 398, 0, 0x00100000d0c },                            // colorF0Red
    { CEC_USER_CONTROL_CODE_F3_GREEN, 399, 0, 0x00100000d0d },                          // colorF1Green
    { CEC_USER_CONTROL_CODE_F4_YELLOW, 400, 0, 0x00100000d0e },                         // colorF2Yellow
};

static const struct cec_key *find_cec_key(int code) {
    for (size_t i = 0; i < sizeof cec_keys / sizeof cec_keys[0]; i++) {
        if (cec_keys[i].code == code) return &cec_keys[i];
    }
    return NULL;
}

// The handler for libcec's keyPress callback (and injectKey). duration 0 = pressed, > 0 = released after that
// many ms (libcec reports a release when the TV sends one or when its own release timer runs out).
static void handle_cec_key(struct cec_plugin *p, int code, bool down) {
    char json[160];
    const struct cec_key *k = find_cec_key(code);

    snprintf(json, sizeof json, "{\"type\":\"key\",\"code\":%d,\"down\":%s,\"mapped\":%s}", code, down ? "true" : "false",
             k != NULL ? "true" : "false");
    emit(p, json);
    pthread_mutex_lock(&p->lock);
    p->keys_in++;
    int held = p->held_code;
    if (down) {
        p->held_code = code;
    } else if (held == code) {
        p->held_code = -1;
    }
    pthread_mutex_unlock(&p->lock);

    // A new key while another is held: release the old one first, so Flutter never sees two keys stuck down.
    if (down && held >= 0 && held != code) {
        const struct cec_key *hk = find_cec_key(held);
        if (hk != NULL) {
            moonfin_key_inject("cec", hk->evdev, hk->keysym, false, hk->logical);
        }
    }
    if (k != NULL && (down || held == code)) {
        moonfin_key_inject("cec", k->evdev, k->keysym, down, k->logical);
    }
}

static void on_key_press(void *cbparam, const cec_keypress *key) {
    handle_cec_key(cbparam, key->keycode, key->duration == 0);
}

// Whether the TV selects this box with the command: <Set Stream Path>, or the <Routing Change> it sends directly before
// that. The one of a receiver only tells which way it points.
static bool selects_us(const struct cec_plugin *p, const cec_command *cmd) {
    const uint8_t *d = cmd->parameters.data;
    if (p->physical_address == 0 || cmd->initiator != CECDEVICE_TV) return false;
    if (cmd->opcode == CEC_OPCODE_SET_STREAM_PATH && cmd->parameters.size >= 2)
        return ((d[0] << 8) | d[1]) == p->physical_address;
    if (cmd->opcode == CEC_OPCODE_ROUTING_CHANGE && cmd->parameters.size >= 4)
        return ((d[2] << 8) | d[3]) == p->physical_address;
    return false;
}

static void on_command(void *cbparam, const cec_command *cmd) {
    struct cec_plugin *p = cbparam;
    char json[160];
    bool selected = selects_us(p, cmd);
    if (selected || (cmd->opcode == CEC_OPCODE_STANDBY && cmd->initiator == CECDEVICE_TV)) {
        pthread_mutex_lock(&p->lock);
        p->selected = selected;
        pthread_mutex_unlock(&p->lock);
    }
    if (cmd->opcode == CEC_OPCODE_STANDBY && cmd->initiator == CECDEVICE_TV) {
        snprintf(json, sizeof json, "{\"type\":\"standby\",\"from\":%d}", cmd->initiator);
        emit(p, json);
        if (p->sleep_with_tv) {
            pthread_mutex_lock(&p->lock);
            push_job_locked(p, JOB_SLEEP);
            pthread_mutex_unlock(&p->lock);
        }
    } else if (cmd->opcode == CEC_OPCODE_ACTIVE_SOURCE || cmd->opcode == CEC_OPCODE_SET_STREAM_PATH ||
               cmd->opcode == CEC_OPCODE_ROUTING_CHANGE) {
        snprintf(json, sizeof json, "{\"type\":\"routing\",\"opcode\":%d,\"from\":%d,\"to\":%d}", cmd->opcode,
                 cmd->initiator, cmd->destination);
        emit(p, json);
    }
}

static void on_source_activated(void *cbparam, const cec_logical_address address, const uint8_t activated) {
    struct cec_plugin *p = cbparam;
    char json[128];
    pthread_mutex_lock(&p->lock);
    p->last_active = activated ? 1 : 0;
    pthread_mutex_unlock(&p->lock);
    snprintf(json, sizeof json, "{\"type\":\"source\",\"address\":%d,\"active\":%s}", address, activated ? "true" : "false");
    emit(p, json);
}

static void on_alert(void *cbparam, const libcec_alert alert, const libcec_parameter param) {
    struct cec_plugin *p = cbparam;
    char json[160];
    (void) param;
    snprintf(json, sizeof json, "{\"type\":\"alert\",\"alert\":%d}", alert);
    emit(p, json);
    if (alert == CEC_ALERT_CONNECTION_LOST) {
        pthread_mutex_lock(&p->lock);
        p->open = false;
        pthread_mutex_unlock(&p->lock);
    }
}

static void on_log(void *cbparam, const cec_log_message *message) {
    struct cec_plugin *p = cbparam;
    if (p->log_libcec || message->level <= CEC_LOG_WARNING) {
        LOG("libcec %d: %s\n", message->level, message->message);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Worker: opens the adapter and runs every libcec call that transmits (they block for the bus round trip).

static void push_job_locked(struct cec_plugin *p, enum job_kind job) {
    if (p->n_jobs < (int) (sizeof p->jobs / sizeof p->jobs[0])) {
        p->jobs[p->n_jobs++] = job;
        pthread_cond_signal(&p->cond);
    }
}

static const char *job_name(enum job_kind j) {
    switch (j) {
        case JOB_ACTIVATE: return "activate";
        case JOB_STANDBY: return "standby";
        case JOB_VOLUME_UP: return "volume_up";
        case JOB_VOLUME_DOWN: return "volume_down";
        case JOB_MUTE: return "mute";
        case JOB_SLEEP: return "sleep";
        case JOB_SLEEP_ALL: return "sleep_all";
        default: return "quit";
    }
}

// Time spent asleep since boot: CLOCK_BOOTTIME counts it, CLOCK_MONOTONIC does not.
static uint64_t asleep_ms(void) {
    struct timespec b, m;
    clock_gettime(CLOCK_BOOTTIME, &b);
    clock_gettime(CLOCK_MONOTONIC, &m);
    return (uint64_t) ((b.tv_sec - m.tv_sec) * 1000 + (b.tv_nsec - m.tv_nsec) / 1000000);
}

// How often the kernel began to go to sleep and called it off, or -1 if it does not say. The TV selecting the box at that
// moment is such a case (CoreELEC/common_drivers pull request 80).
static long cancelled_sleeps(void) {
    const char *path = getenv("MOONFIN_CEC_SLEEP_FAILS");
    long n = -1;
    FILE *f = fopen(path != NULL && *path ? path : "/sys/power/suspend_stats/fail", "r");
    if (f == NULL) return -1;
    if (fscanf(f, "%ld", &n) != 1) n = -1;
    fclose(f);
    return n;
}

// Whether somebody at the box ended the last sleep. The kernel's numbers (include/linux/amlogic/pm.h): 2 infrared,
// 4 Bluetooth, 6 the power button, 9 another remote. The others are the TV (8), a timer (3) and the network. Without
// the file nobody can tell, and the wake counts as one by the remote.
static bool woken_by_user(int *reason) {
    const char *path = getenv("MOONFIN_CEC_WAKE_REASON");
    *reason = -1;
    FILE *f = fopen(path != NULL && *path ? path : "/sys/class/meson_pm/suspend_reason", "r");
    if (f == NULL) return true;
    if (fscanf(f, "%d", reason) != 1) *reason = -1;
    fclose(f);
    return *reason == -1 || *reason == 2 || *reason == 4 || *reason == 6 || *reason == 9;
}

static void close_adapter(struct cec_plugin *p) {
    pthread_mutex_lock(&p->lock);
    p->open = false;
    p->volume_held = 0;
    pthread_mutex_unlock(&p->lock);
    if (p->conn != NULL) {
        libcec_close(p->conn);
        libcec_destroy(p->conn);
        p->conn = NULL;
    }
}

// Stop playback, put the box to sleep and return once it is awake again with the adapter open. Kodi closes the
// adapter for a sleep too: the kernel's CEC driver answers the bus and wakes the box while it is closed.
// Power pressed while the box is still closing down because the TV went off means "on again", not a second "off": the
// box then stays awake. After Power itself, more presses are the same one repeated. The same goes for a TV that selects
// the box in that time; it already gets its answer from libcec.
// Returns whether the TV is to be turned on now: not if the box should have slept and did not, and not if something
// other than its remote woke it. The TV may then be showing something else.
static bool sleep_box(struct cec_plugin *p, bool tv_too) {
    pthread_mutex_lock(&p->lock);
    bool stale = p->slept_at != 0 && now_ms() - p->slept_at < (p->test_mode ? 300 : 5000);
    pthread_mutex_unlock(&p->lock);
    if (stale) return false;

    const struct cec_key *stop = find_cec_key(CEC_USER_CONTROL_CODE_STOP);
    moonfin_key_inject("cec", stop->evdev, stop->keysym, true, stop->logical);
    moonfin_key_inject("cec", stop->evdev, stop->keysym, false, stop->logical);
    if (tv_too) libcec_standby_devices(p->conn, CECDEVICE_TV);
    usleep(p->test_mode ? 50000 : 2000000);  // the player closes and reports its position
    if (!tv_too) {
        pthread_mutex_lock(&p->lock);
        bool on_again = false;
        for (int i = 0; i < p->n_jobs; i++) on_again |= p->jobs[i] == JOB_SLEEP_ALL;
        if (on_again) p->slept_at = now_ms();  // the presses still waiting are then dropped as repeats
        bool selected = p->selected;
        pthread_mutex_unlock(&p->lock);
        if (on_again) {
            LOG("sleep: Power was pressed, staying on\n");
            return true;
        }
        if (selected) {
            LOG("sleep: the TV selected the box again, staying on\n");
            return false;
        }
    }
    close_adapter(p);
    // Closing takes a moment, and what the TV selects in it no longer gets an answer from libcec. The kernel looks after
    // whatever comes later.
    pthread_mutex_lock(&p->lock);
    bool selected_late = !tv_too && p->selected;
    pthread_mutex_unlock(&p->lock);
    if (selected_late) {
        LOG("sleep: the TV selected the box while it was closing down, staying on\n");
        if (!open_adapter(p)) LOG("after sleep: %s\n", p->open_error);
        return true;
    }

    // The command returns before the sleep. A sleep that was called off never shows in the clock, so watch the kernel's
    // count too: the TV may have selected the box and waits for the answer, which needs the adapter.
    uint64_t before = asleep_ms();
    long cancelled_before = cancelled_sleeps();
    int rc = system(p->sleep_command);
    bool cancelled = cancelled_sleeps() > cancelled_before;
    bool slept = p->test_mode && rc == 0 && !cancelled;
    for (int i = 0; rc == 0 && i < 150 && !slept && !cancelled; i++) {
        usleep(200000);
        slept = asleep_ms() > before + 200;
        cancelled = !slept && cancelled_sleeps() > cancelled_before;
    }
    if (!open_adapter(p)) LOG("after sleep: %s\n", p->open_error);
    pthread_mutex_lock(&p->lock);
    p->slept_at = now_ms();
    // What queued up meanwhile belongs to before the sleep; only a quit still counts.
    bool quit = false;
    for (int i = 0; i < p->n_jobs; i++) quit |= p->jobs[i] == JOB_QUIT;
    p->n_jobs = 0;
    if (quit) push_job_locked(p, JOB_QUIT);
    pthread_mutex_unlock(&p->lock);
    if (!slept) {
        LOG("sleep: %s (rc %d)\n", cancelled ? "the kernel called it off, staying on" : "did not sleep", rc);
        return false;
    }
    int reason;
    bool user = woken_by_user(&reason);
    LOG("sleep: slept, woken by %s (%d)\n", user ? "the remote" : "something else, leaving the TV alone", reason);
    return user;
}

static void run_job(struct cec_plugin *p, enum job_kind job) {
    int r1 = -1, r2 = -1, r3 = -1;
    uint64_t t = now_ms();
    switch (job) {
        case JOB_ACTIVATE:
            // Wake the TV, then take the input. The TV brings the receiver up itself (over CEC); never libcec's power-on
            // for the AVR, a toggle key that turned a receiver that was on off again.
            r1 = libcec_power_on_devices(p->conn, CECDEVICE_TV);
            r3 = libcec_set_active_source(p->conn, CEC_DEVICE_TYPE_RESERVED);
            break;
        case JOB_STANDBY:
            // Standby to the TV only: many TVs then send its own standby to every device and takes the receiver
            // with it, and keeps the receiver as its sound output, so the next wake brings the receiver back up.
            r1 = libcec_standby_devices(p->conn, CECDEVICE_TV);
            break;
        case JOB_VOLUME_UP: r1 = libcec_volume_up(p->conn, 1); break;
        case JOB_VOLUME_DOWN: r1 = libcec_volume_down(p->conn, 1); break;
        case JOB_MUTE: r1 = libcec_audio_toggle_mute(p->conn); break;
        case JOB_SLEEP:
        case JOB_SLEEP_ALL:
            r1 = sleep_box(p, job == JOB_SLEEP_ALL);
            if (r1 && p->conn != NULL) {
                r2 = libcec_power_on_devices(p->conn, CECDEVICE_TV);
                r3 = libcec_set_active_source(p->conn, CEC_DEVICE_TYPE_RESERVED);
            }
            break;
        default: break;
    }
    char json[192];
    snprintf(json, sizeof json, "{\"type\":\"action\",\"action\":\"%s\",\"results\":[%d,%d,%d],\"ms\":%" PRIu64 "}",
             job_name(job), r1, r2, r3, now_ms() - t);
    emit(p, json);
    pthread_mutex_lock(&p->lock);
    p->actions_done++;
    pthread_mutex_unlock(&p->lock);
}

// The address in the display's EDID, else the last one seen, else 0 (libcec detects it).
static uint16_t find_physical_address(void) {
    const char *edid = getenv("MOONFIN_CEC_EDID");
    const char *dir = getenv("MOONFIN_DATA_DIR");
    char line[256], kept[512] = "";
    unsigned a = 0, b = 0, c = 0, d = 0, old = 0;
    bool found = false;
    if (dir != NULL && *dir) snprintf(kept, sizeof kept, "%s/cec-address", dir);
    FILE *f = fopen(edid != NULL && *edid ? edid : "/sys/class/amhdmitx/amhdmitx0/edid", "r");
    if (f != NULL) {
        while (!found && fgets(line, sizeof line, f) != NULL) {
            const char *s = strstr(line, "Source Physical Address[a.b.c.d]:");
            found = s != NULL && sscanf(strchr(s, ':') + 1, " %x.%x.%x.%x", &a, &b, &c, &d) == 4 && a >= 1 && a <= 14 &&
                    b <= 15 && c <= 15 && d <= 15;
        }
        fclose(f);
    }
    f = *kept ? fopen(kept, "r") : NULL;
    if (f != NULL) {
        if (fscanf(f, "%x", &old) != 1 || old < 0x1000 || old >= 0xf000) old = 0;
        fclose(f);
    }
    if (!found) return (uint16_t) old;
    unsigned address = a << 12 | b << 8 | c << 4 | d;
    if (address != old && *kept && (f = fopen(kept, "w")) != NULL) {
        fprintf(f, "%04x\n", address);
        fclose(f);
    }
    return (uint16_t) address;
}

static bool env_flag(const char *name, bool def) {
    const char *v = getenv(name);
    if (v == NULL || !*v) return def;
    return strcmp(v, "0") != 0 && strcmp(v, "false") != 0 && strcmp(v, "no") != 0;
}

// The firmware also wakes the box when a receiver or switch reports that it points to it, whatever the TV shows. This tells
// the driver to sleep on then (kernel/patches/common_drivers-0010). Without that patch there is no such file.
static void let_only_the_tv_wake(bool tv_only) {
    const char *path = getenv("MOONFIN_CEC_WAKE_FILE");
    FILE *f = fopen(path != NULL && *path ? path : "/sys/class/aocec/wake_tv_only", "r+");
    if (f == NULL) return;
    fputs(tv_only ? "1" : "0", f);
    fclose(f);
}

static bool open_adapter(struct cec_plugin *p) {
    libcec_clear_configuration(&p->config);
    p->config.clientVersion = LIBCEC_VERSION_CURRENT;
    const char *name = getenv("MOONFIN_CEC_NAME");
    snprintf(p->config.strDeviceName, sizeof p->config.strDeviceName, "%s", name != NULL && *name ? name : "CoreELEC");
    p->config.deviceTypes.types[0] = CEC_DEVICE_TYPE_PLAYBACK_DEVICE;
    if (!p->fixed_address) p->physical_address = find_physical_address();
    p->config.iPhysicalAddress = p->physical_address;
    p->config.bActivateSource = 0;
    p->config.bPowerOffOnStandby = 0;
    p->config.bAutoWakeAVR = 0;
    p->config.comboKey = CEC_USER_CONTROL_CODE_UNKNOWN;  // STOP is a key, not a combo prefix
    // wakeDevices and powerOffDevices stay empty (cleared): opening and closing never power anything.

    memset(&p->callbacks, 0, sizeof p->callbacks);
    p->callbacks.logMessage = on_log;
    p->callbacks.keyPress = on_key_press;
    p->callbacks.commandReceived = on_command;
    p->callbacks.alert = on_alert;
    p->callbacks.sourceActivated = on_source_activated;
    p->config.callbacks = &p->callbacks;
    p->config.callbackParam = p;

    p->conn = libcec_initialise(&p->config);
    if (p->conn == NULL) {
        snprintf(p->open_error, sizeof p->open_error, "libcec_initialise failed");
        return false;
    }

    const char *port = getenv("MOONFIN_CEC_PORT");
    if (port != NULL && *port) {
        snprintf(p->port, sizeof p->port, "%s", port);
    } else {
        cec_adapter_descriptor list[4];
        int8_t n = libcec_detect_adapters(p->conn, list, 4, NULL, 1);
        if (n > 0) {
            snprintf(p->port, sizeof p->port, "%s", list[0].strComName);
        } else {
            snprintf(p->port, sizeof p->port, "%s", CEC_AOCEC_VIRTUAL_COM);
        }
    }
    uint64_t t = now_ms();
    if (!libcec_open(p->conn, p->port, 10000)) {
        snprintf(p->open_error, sizeof p->open_error, "libcec_open(%s) failed (Kodi still holding /dev/aocec?)", p->port);
        libcec_destroy(p->conn);
        p->conn = NULL;
        return false;
    }
    let_only_the_tv_wake(!env_flag("MOONFIN_CEC_WAKE_BY_RECEIVER", false));
    cec_logical_addresses la = libcec_get_logical_addresses(p->conn);
    p->logical_address = la.primary;
    char json[256];
    snprintf(json, sizeof json,
             "{\"type\":\"ready\",\"port\":\"%s\",\"logicalAddress\":%d,\"physicalAddress\":\"%04x\",\"openMs\":%" PRIu64
             ",\"lib\":\"%s\"}",
             p->port, la.primary, p->physical_address, now_ms() - t, "libcec");
    LOG("open: %s\n", json);
    pthread_mutex_lock(&p->lock);
    p->open = true;
    snprintf(p->ready_json, sizeof p->ready_json, "%s", json);
    pthread_mutex_unlock(&p->lock);
    emit(p, json);
    return true;
}

static void *worker(void *arg) {
    struct cec_plugin *p = arg;

    if (!open_adapter(p)) {
        LOG("%s\n", p->open_error);
        char json[320];
        snprintf(json, sizeof json, "{\"type\":\"closed\",\"error\":\"%s\"}", p->open_error);
        pthread_mutex_lock(&p->lock);
        snprintf(p->ready_json, sizeof p->ready_json, "%s", json);
        pthread_mutex_unlock(&p->lock);
        emit(p, json);
        return NULL;
    }
    if (p->activate_on_start) {
        run_job(p, JOB_ACTIVATE);
    }

    pthread_mutex_lock(&p->lock);
    for (;;) {
        if (p->n_jobs == 0) {
            if (p->volume_held) {
                struct timespec ts;
                clock_gettime(CLOCK_MONOTONIC, &ts);
                if (ts.tv_sec > p->volume_next.tv_sec ||
                    (ts.tv_sec == p->volume_next.tv_sec && ts.tv_nsec >= p->volume_next.tv_nsec)) {
                    push_job_locked(p, (enum job_kind) p->volume_held);
                    p->volume_next = ts;
                    p->volume_next.tv_nsec += VOLUME_REPEAT_MS * 1000000L;
                    if (p->volume_next.tv_nsec >= 1000000000L) {
                        p->volume_next.tv_sec++;
                        p->volume_next.tv_nsec -= 1000000000L;
                    }
                } else {
                    pthread_cond_timedwait(&p->cond, &p->lock, &p->volume_next);
                }
                continue;
            }
            pthread_cond_wait(&p->cond, &p->lock);
            continue;
        }
        enum job_kind job = p->jobs[0];
        memmove(p->jobs, p->jobs + 1, sizeof p->jobs[0] * (--p->n_jobs));
        if (job == JOB_QUIT) {
            break;
        }
        pthread_mutex_unlock(&p->lock);
        if (p->conn != NULL) run_job(p, job);
        pthread_mutex_lock(&p->lock);
    }
    pthread_mutex_unlock(&p->lock);

    close_adapter(p);
    LOG("closed\n");
    return NULL;
}

// ---------------------------------------------------------------------------------------------------------------
// Called by the key map (input_plugin.c) on the platform thread.

bool moonfin_cec_is_open(void) {
    struct cec_plugin *p = g_cec;
    if (p == NULL) return false;
    pthread_mutex_lock(&p->lock);
    bool open = p->open;
    pthread_mutex_unlock(&p->lock);
    return open;
}

const char *moonfin_cec_action_name(enum moonfin_cec_action action) {
    switch (action) {
        case MOONFIN_CEC_POWER: return "power";
        case MOONFIN_CEC_ACTIVATE: return "activate";
        case MOONFIN_CEC_STANDBY: return "standby";
        case MOONFIN_CEC_VOLUME_UP: return "volume_up";
        case MOONFIN_CEC_VOLUME_DOWN: return "volume_down";
        case MOONFIN_CEC_MUTE: return "mute";
    }
    return "?";
}

int moonfin_cec_key_action(enum moonfin_cec_action action, bool is_down, const char *device) {
    struct cec_plugin *p = g_cec;
    if (p == NULL) return ENODEV;
    pthread_mutex_lock(&p->lock);
    // A release belongs to whoever took the press: Power closes the adapter for the sleep, maybe before the release.
    const unsigned bit = 1u << action;
    if (is_down ? !p->open : !(p->taken & bit)) {
        pthread_mutex_unlock(&p->lock);
        return ENODEV;
    }
    p->taken = is_down ? p->taken | bit : p->taken & ~bit;
    switch (action) {
        case MOONFIN_CEC_POWER:
            if (is_down) push_job_locked(p, JOB_SLEEP_ALL);
            break;
        case MOONFIN_CEC_ACTIVATE:
            if (is_down) push_job_locked(p, JOB_ACTIVATE);
            break;
        case MOONFIN_CEC_STANDBY:
            if (is_down) push_job_locked(p, JOB_STANDBY);
            break;
        case MOONFIN_CEC_VOLUME_UP:
        case MOONFIN_CEC_VOLUME_DOWN: {
            enum job_kind job = action == MOONFIN_CEC_VOLUME_UP ? JOB_VOLUME_UP : JOB_VOLUME_DOWN;
            if (is_down) {
                push_job_locked(p, job);
                p->volume_held = job;
                clock_gettime(CLOCK_MONOTONIC, &p->volume_next);
                p->volume_next.tv_nsec += VOLUME_REPEAT_DELAY_MS * 1000000L;
                if (p->volume_next.tv_nsec >= 1000000000L) {
                    p->volume_next.tv_sec++;
                    p->volume_next.tv_nsec -= 1000000000L;
                }
            } else if (p->volume_held == (int) job) {
                p->volume_held = 0;
                pthread_cond_signal(&p->cond);
            }
            break;
        }
        case MOONFIN_CEC_MUTE:
            if (is_down) push_job_locked(p, JOB_MUTE);
            break;
    }
    pthread_mutex_unlock(&p->lock);
    return 0;
}

// ---------------------------------------------------------------------------------------------------------------
// Channels.

static void on_method_call(void *userdata, const FlutterPlatformMessage *message) {
    struct cec_plugin *p = userdata;
    const FlutterPlatformMessageResponseHandle *h = message->response_handle;
    struct platch_obj obj;

    if (platch_decode(message->message, message->message_size, kStandardMethodCall, &obj) != 0) {
        platch_respond_error_std(h, "malformed", "could not decode the method call", NULL);
        return;
    }
    const char *m = obj.method;
    if (strcmp(m, "getState") == 0) {
        char json[640];
        pthread_mutex_lock(&p->lock);
        snprintf(json, sizeof json,
                 "{\"open\":%s,\"port\":\"%s\",\"error\":\"%s\",\"physicalAddress\":\"%04x\",\"keysIn\":%lu,"
                 "\"actionsDone\":%lu,\"activeSource\":%d,\"testMode\":%s}",
                 p->open ? "true" : "false", p->port, p->open_error, p->physical_address, p->keys_in, p->actions_done,
                 p->last_active, p->test_mode ? "true" : "false");
        pthread_mutex_unlock(&p->lock);
        platch_respond_success_std(h, &STDSTRING(json));
    } else if (strcmp(m, "injectKey") == 0) {
        struct std_value *code = obj.std_arg.type == kStdMap ? stdmap_get_str(&obj.std_arg, "code") : NULL;
        struct std_value *down = obj.std_arg.type == kStdMap ? stdmap_get_str(&obj.std_arg, "down") : NULL;
        if (!p->test_mode) {
            platch_respond_error_std(h, "disabled", "injectKey needs MOONFIN_CEC_TEST=1", NULL);
        } else if (code == NULL || !STDVALUE_IS_INT(*code) || down == NULL || !STDVALUE_IS_BOOL(*down)) {
            platch_respond_illegal_arg_std(h, "injectKey needs code (int) and down (bool)");
        } else {
            handle_cec_key(p, (int) STDVALUE_AS_INT(*code), STDVALUE_AS_BOOL(*down));
            platch_respond_success_std(h, &STDBOOL(true));
        }
    } else {
        enum moonfin_cec_action action;
        bool known = true;
        if (strcmp(m, "activateSource") == 0) action = MOONFIN_CEC_ACTIVATE;
        else if (strcmp(m, "standby") == 0) action = MOONFIN_CEC_STANDBY;
        else if (strcmp(m, "volumeUp") == 0) action = MOONFIN_CEC_VOLUME_UP;
        else if (strcmp(m, "volumeDown") == 0) action = MOONFIN_CEC_VOLUME_DOWN;
        else if (strcmp(m, "toggleMute") == 0) action = MOONFIN_CEC_MUTE;
        else known = false;
        if (!known) {
            platch_respond_not_implemented(h);
        } else {
            int ok = moonfin_cec_key_action(action, true, "app");
            if (ok == 0 && (action == MOONFIN_CEC_VOLUME_UP || action == MOONFIN_CEC_VOLUME_DOWN)) {
                moonfin_cec_key_action(action, false, "app");  // one step
            }
            platch_respond_success_std(h, &STDBOOL(ok == 0));
        }
    }
    platch_free_obj(&obj);
}

static void on_event_channel_call(void *userdata, const FlutterPlatformMessage *message) {
    struct cec_plugin *p = userdata;
    struct platch_obj obj;
    if (platch_decode(message->message, message->message_size, kStandardMethodCall, &obj) != 0) {
        platch_respond_error_std(message->response_handle, "malformed", "could not decode the call", NULL);
        return;
    }
    if (strcmp(obj.method, "listen") == 0 || strcmp(obj.method, "cancel") == 0) {
        bool listen = strcmp(obj.method, "listen") == 0;
        char ready[256];
        pthread_mutex_lock(&p->lock);
        p->listening = listen;
        snprintf(ready, sizeof ready, "%s", p->ready_json);
        pthread_mutex_unlock(&p->lock);
        platch_respond_success_std(message->response_handle, &STDNULL);
        // The adapter opens on the worker, usually before Dart subscribes: a new listener gets the current
        // "ready" (or "closed") event first, so the app never misses it.
        if (listen && ready[0] != 0) {
            platch_send_success_event_std(EVENT_CHANNEL, &STDSTRING(ready));
        }
    } else {
        platch_respond_not_implemented(message->response_handle);
    }
    platch_free_obj(&obj);
}

static enum plugin_init_result cec_init(struct flutterpi *flutterpi, void **userdata_out) {
    if (!env_flag("MOONFIN_CEC", true)) {
        LOG("MOONFIN_CEC=0: HDMI-CEC off\n");
        return PLUGIN_INIT_RESULT_NOT_APPLICABLE;
    }
    struct cec_plugin *p = calloc(1, sizeof *p);
    if (p == NULL) {
        return PLUGIN_INIT_RESULT_ERROR;
    }
    pthread_mutex_init(&p->lock, NULL);
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&p->cond, &ca);
    pthread_condattr_destroy(&ca);
    p->held_code = -1;
    p->last_active = -1;
    const char *phys = getenv("MOONFIN_CEC_PHYS");
    p->fixed_address = phys != NULL && *phys;
    if (p->fixed_address) p->physical_address = (uint16_t) strtoul(phys, NULL, 16);
    p->sleep_with_tv = env_flag("MOONFIN_CEC_SLEEP_WITH_TV", true);
    const char *sleep_command = getenv("MOONFIN_CEC_SLEEP_COMMAND");
    p->sleep_command = sleep_command != NULL && *sleep_command ? sleep_command : "systemctl suspend";
    p->activate_on_start = env_flag("MOONFIN_CEC_ACTIVATE_ON_START", false);
    p->test_mode = env_flag("MOONFIN_CEC_TEST", false);
    p->log_libcec = env_flag("MOONFIN_CEC_LOG", false);

    struct plugin_registry *reg = flutterpi_get_plugin_registry(flutterpi);
    if (plugin_registry_set_receiver_v2_locked(reg, METHOD_CHANNEL, on_method_call, p) != 0 ||
        plugin_registry_set_receiver_v2_locked(reg, EVENT_CHANNEL, on_event_channel_call, p) != 0) {
        free(p);
        return PLUGIN_INIT_RESULT_ERROR;
    }
    g_cec = p;
    // The adapter opens on the worker: libcec_open takes a while and must not hold up the first frame.
    if (pthread_create(&p->thread, NULL, worker, p) == 0) {
        p->thread_started = true;
    } else {
        LOG("could not start the CEC thread\n");
    }
    *userdata_out = p;
    return PLUGIN_INIT_RESULT_INITIALIZED;
}

static void cec_deinit(struct flutterpi *flutterpi, void *userdata) {
    struct cec_plugin *p = userdata;
    struct plugin_registry *reg = flutterpi_get_plugin_registry(flutterpi);
    plugin_registry_remove_receiver_v2_locked(reg, METHOD_CHANNEL);
    plugin_registry_remove_receiver_v2_locked(reg, EVENT_CHANNEL);
    pthread_mutex_lock(&p->lock);
    p->listening = false;
    p->volume_held = 0;
    push_job_locked(p, JOB_QUIT);
    pthread_mutex_unlock(&p->lock);
    if (p->thread_started) {
        pthread_join(p->thread, NULL);  // closes the adapter (libcec_close), so Kodi can take it again
    }
    g_cec = NULL;
    free(p);
}

FLUTTERPI_PLUGIN("moonfin cec", moonfin_cec, cec_init, cec_deinit)
