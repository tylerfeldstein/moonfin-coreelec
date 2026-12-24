// SPDX-License-Identifier: MIT
//
// input_plugin: the key map of the Moonfin shell.
//
// Installs the filter of patch 0007 (src/moonfin_key_hook.h). Every key, from libinput (the UR02 over Bluetooth,
// meson-ir, any keyboard) or injected from HDMI-CEC (cec_plugin.c, device "cec"), is looked up in the key map file:
//
//   MOONFIN_KEYMAP   path of the key map (default: <bundle>/keymap.conf). Format: shell/keymap/keymap.conf
//   MOONFIN_KEYLOG   path of a JSON-lines key log (default: none); one line per key edge with the device, evdev
//                    code, keysym, the rule that matched and what was done. For tests and evidence.
//   MOONFIN_KEY_REPEAT  "<delay_ms>,<interval_ms>" for held keys (default "500,50", Android TV's timing, which
//                    Moonfin's TV UI is tuned for); "0" turns repeats off.
//   MOONFIN_KEY_REPEAT_MAX_MS  a held key stops repeating after this long (default 30000), in case its release is
//                    lost (a Bluetooth disconnect while held).
//
// A rule gives the key a Flutter logical key id (sent as specifiedLogicalKey, so the framework's GTK table is not
// consulted), drops it, or routes it to HDMI-CEC (power, volume, mute). Keys with no rule pass unchanged.
//
// Key repeat: libinput reports no repeats (the kernel's autorepeat events are dropped), so without this a held
// D-pad key would move focus once. The last key pressed that reaches the app repeats while it is held, as on Android:
// the same GTK keydown message is sent again, which the framework turns into a KeyRepeatEvent (Moonfin's
// isActionable, the player's growing seek). Keys from HDMI-CEC do not repeat here: the TV repeats its own
// <User Control Pressed>. Only non-character keys repeat (keysyms 0xff00-0xffff and the XF86 range, or a key the
// map gives a logical id): the repeat message carries no character, so a held letter would type nothing anyway.

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "flutter-pi.h"
#include "moonfin_key_hook.h"
#include "pluginregistry.h"
#include "plugins/raw_keyboard.h"

#include "moonfin_shell.h"

#define LOG(...) fprintf(stderr, "[input] " __VA_ARGS__)

enum rule_kind { RULE_KEY, RULE_DROP, RULE_CEC, RULE_DROP_IF_CEC };

struct rule {
    char device[64];      // "*" = any device
    int evdev_code;       // -1 = any code
    enum rule_kind kind;
    int64_t logical;      // RULE_KEY
    enum moonfin_cec_action cec;  // RULE_CEC
    int line;
};

// The held key that repeats. Fields are written on the platform thread (key edges) and read by the repeat thread,
// under lock.
struct repeat_state {
    pthread_t thread;
    bool thread_started;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    bool quit;
    bool armed;
    uint64_t gen;  // bumped on every arm and disarm; a posted repeat whose gen is stale is not sent
    uint32_t evdev_code, keysym;
    int64_t logical;
    uint64_t start_ms, next_ms;
    int delay_ms, interval_ms, max_ms;
    unsigned long sent;
};

struct input_plugin {
    struct rule *rules;
    int n_rules;
    char path[512];
    struct repeat_state rep;
};

static FILE *keylog;
static pthread_mutex_t keylog_lock = PTHREAD_MUTEX_INITIALIZER;
static struct timespec t0;

void moonfin_keylog(const char *json_line) {
    pthread_mutex_lock(&keylog_lock);
    if (keylog != NULL) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        long ms = (ts.tv_sec - t0.tv_sec) * 1000 + (ts.tv_nsec - t0.tv_nsec) / 1000000;
        struct timespec rt;
        clock_gettime(CLOCK_REALTIME, &rt);
        fprintf(keylog, "{\"t_ms\":%ld,\"wall\":%.3f,%s\n", ms, rt.tv_sec + rt.tv_nsec / 1e9, json_line + 1);
        fflush(keylog);
    }
    pthread_mutex_unlock(&keylog_lock);
}

// The evdev names the key map may use (linux/input-event-codes.h). Numbers work too.
static const struct {
    const char *name;
    int code;
} key_names[] = {
    { "KEY_BACKSPACE", 14 },    { "KEY_ENTER", 28 },        { "KEY_ESC", 1 },          { "KEY_HOME", 102 },
    { "KEY_UP", 103 },          { "KEY_PAGEUP", 104 },      { "KEY_LEFT", 105 },       { "KEY_RIGHT", 106 },
    { "KEY_END", 107 },         { "KEY_DOWN", 108 },        { "KEY_PAGEDOWN", 109 },   { "KEY_MUTE", 113 },
    { "KEY_VOLUMEDOWN", 114 },  { "KEY_VOLUMEUP", 115 },    { "KEY_POWER", 116 },      { "KEY_PAUSE", 119 },
    { "KEY_MENU", 139 },        { "KEY_BACK", 158 },        { "KEY_NEXTSONG", 163 },   { "KEY_PLAYPAUSE", 164 },
    { "KEY_PREVIOUSSONG", 165 }, { "KEY_STOPCD", 166 },     { "KEY_REWIND", 168 },     { "KEY_HOMEPAGE", 172 },
    { "KEY_EXIT", 174 },        { "KEY_PLAYCD", 200 },      { "KEY_PAUSECD", 201 },    { "KEY_PLAY", 207 },
    { "KEY_FASTFORWARD", 208 }, { "KEY_SEARCH", 217 },      { "KEY_SELECT", 353 },     { "KEY_INFO", 358 },
    { "KEY_SUBTITLE", 370 },    { "KEY_EPG", 365 },         { "KEY_RED", 398 },        { "KEY_GREEN", 399 },
    { "KEY_YELLOW", 400 },      { "KEY_BLUE", 401 },        { "KEY_CHANNELUP", 402 },  { "KEY_CHANNELDOWN", 403 },
    { "KEY_CONTEXT_MENU", 438 }, { "KEY_AUDIO", 392 },      { "KEY_STOP", 128 },       { "KEY_RECORD", 167 },
};

static int parse_code(const char *s) {
    if (strcmp(s, "*") == 0) return -1;
    for (size_t i = 0; i < sizeof key_names / sizeof key_names[0]; i++) {
        if (strcmp(s, key_names[i].name) == 0) return key_names[i].code;
    }
    char *end;
    long v = strtol(s, &end, 0);
    if (*end != 0 || v < 0 || v > 0x2ff) return -2;
    return (int) v;
}

static const struct {
    const char *name;
    enum moonfin_cec_action action;
} cec_names[] = {
    { "power", MOONFIN_CEC_POWER },         { "activate", MOONFIN_CEC_ACTIVATE }, { "standby", MOONFIN_CEC_STANDBY },
    { "volume_up", MOONFIN_CEC_VOLUME_UP }, { "volume_down", MOONFIN_CEC_VOLUME_DOWN }, { "mute", MOONFIN_CEC_MUTE },
};

// Splits a line into up to 4 tokens; a token may be double-quoted (device names have spaces).
static int tokenize(char *line, char **tok, int max) {
    int n = 0;
    char *p = line;
    while (n < max) {
        while (*p == ' ' || *p == '\t') p++;
        if (*p == 0 || *p == '#' || *p == '\n' || *p == '\r') break;
        if (*p == '"') {
            tok[n++] = ++p;
            while (*p && *p != '"') p++;
            if (*p) *p++ = 0;
        } else {
            tok[n++] = p;
            while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r' && *p != '#') p++;
            if (*p == '#') { *p = 0; break; }
            if (*p) *p++ = 0;
        }
    }
    return n;
}

static int load_keymap(struct input_plugin *p) {
    FILE *f = fopen(p->path, "r");
    if (f == NULL) {
        LOG("no key map at %s (%s); keys pass unchanged\n", p->path, strerror(errno));
        return ENOENT;
    }
    char line[512];
    int lineno = 0;
    while (fgets(line, sizeof line, f) != NULL) {
        lineno++;
        char *tok[4];
        int n = tokenize(line, tok, 4);
        if (n == 0) continue;
        struct rule r = { .line = lineno };
        if (n < 3) goto bad;
        snprintf(r.device, sizeof r.device, "%s", tok[0]);
        r.evdev_code = parse_code(tok[1]);
        if (r.evdev_code == -2) goto bad;
        if (strcmp(tok[2], "drop") == 0) {
            r.kind = RULE_DROP;
        } else if (strcmp(tok[2], "drop_if_cec") == 0) {
            r.kind = RULE_DROP_IF_CEC;
        } else if (strcmp(tok[2], "key") == 0 && n == 4) {
            char *end;
            r.kind = RULE_KEY;
            r.logical = strtoll(tok[3], &end, 0);
            if (*end != 0 || r.logical <= 0) goto bad;
        } else if (strcmp(tok[2], "cec") == 0 && n == 4) {
            r.kind = RULE_CEC;
            size_t i;
            for (i = 0; i < sizeof cec_names / sizeof cec_names[0]; i++) {
                if (strcmp(tok[3], cec_names[i].name) == 0) break;
            }
            if (i == sizeof cec_names / sizeof cec_names[0]) goto bad;
            r.cec = cec_names[i].action;
        } else {
            goto bad;
        }
        struct rule *rules = realloc(p->rules, sizeof *rules * (p->n_rules + 1));
        if (rules == NULL) break;
        p->rules = rules;
        p->rules[p->n_rules++] = r;
        continue;
bad:
        LOG("%s:%d: cannot parse this line; ignored\n", p->path, lineno);
    }
    fclose(f);
    LOG("key map %s: %d rules\n", p->path, p->n_rules);
    return 0;
}

// The first rule that matches wins; rules naming a device come first in the file by convention.
static const struct rule *match(struct input_plugin *p, const char *device, uint32_t code) {
    for (int i = 0; i < p->n_rules; i++) {
        const struct rule *r = &p->rules[i];
        if (r->evdev_code != -1 && (uint32_t) r->evdev_code != code) continue;
        if (strcmp(r->device, "*") != 0 && (device == NULL || strcmp(r->device, device) != 0)) continue;
        return r;
    }
    return NULL;
}

static void json_escape(char *out, size_t size, const char *s) {
    size_t o = 0;
    for (; s != NULL && *s && o + 7 < size; s++) {
        if (*s == '"' || *s == '\\') {
            out[o++] = '\\';
            out[o++] = *s;
        } else if ((unsigned char) *s < 0x20) {
            o += snprintf(out + o, size - o, "\\u%04x", (unsigned char) *s);
        } else {
            out[o++] = *s;
        }
    }
    out[o] = 0;
}

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000u + (uint64_t) ts.tv_nsec / 1000000u;
}

static void ms_to_timespec(uint64_t ms, struct timespec *ts) {
    ts->tv_sec = (time_t) (ms / 1000u);
    ts->tv_nsec = (long) (ms % 1000u) * 1000000L;
}

struct repeat_task {
    struct input_plugin *p;
    uint64_t gen;
};

// On the platform thread, the same thread the key edges arrive on, so a release cannot slip between the check and
// the send.
static int on_repeat_task(void *userdata) {
    struct repeat_task *t = userdata;
    struct repeat_state *r = &t->p->rep;
    pthread_mutex_lock(&r->lock);
    bool send = r->armed && r->gen == t->gen;
    uint32_t evdev = r->evdev_code, keysym = r->keysym;
    int64_t logical = r->logical;
    if (send) r->sent++;
    pthread_mutex_unlock(&r->lock);
    free(t);
    if (send) {
        rawkb_send_gtk_keyevent(0, keysym, evdev + 8u, 0, true, logical);
    }
    return 0;
}

static void *repeat_thread(void *arg) {
    struct input_plugin *p = arg;
    struct repeat_state *r = &p->rep;
    pthread_mutex_lock(&r->lock);
    while (!r->quit) {
        if (!r->armed) {
            pthread_cond_wait(&r->cond, &r->lock);
            continue;
        }
        uint64_t now = mono_ms();
        if (now < r->next_ms) {
            struct timespec ts;
            ms_to_timespec(r->next_ms, &ts);
            pthread_cond_timedwait(&r->cond, &r->lock, &ts);
            continue;
        }
        if (r->max_ms > 0 && now - r->start_ms >= (uint64_t) r->max_ms) {
            LOG("key %u held over %d ms: repeat stopped\n", r->evdev_code, r->max_ms);
            r->armed = false;
            r->gen++;
            continue;
        }
        r->next_ms += (uint64_t) r->interval_ms;
        if (r->next_ms < now) r->next_ms = now + (uint64_t) r->interval_ms;  // never burst after a stall
        struct repeat_task *t = malloc(sizeof *t);
        if (t != NULL) {
            t->p = p;
            t->gen = r->gen;
            // Not with our lock held: posting takes flutter-pi's event loop lock, which the platform thread holds
            // while it calls repeat_on_key. gen drops the task if the key changes meanwhile.
            pthread_mutex_unlock(&r->lock);
            if (flutterpi_post_platform_task(on_repeat_task, t) != 0) free(t);
            pthread_mutex_lock(&r->lock);
        }
    }
    pthread_mutex_unlock(&r->lock);
    return NULL;
}

static bool is_repeatable(const struct moonfin_key_event *ev, int64_t logical) {
    if (ev->keysym >= 0xffe1 && ev->keysym <= 0xffee) return false;  // modifiers (Shift_L .. Hyper_R)
    if (logical != 0) return true;
    return (ev->keysym >= 0xff00 && ev->keysym <= 0xffff) || (ev->keysym >= 0x10080000 && ev->keysym <= 0x1008ffff);
}

// Called for every key edge that reaches the app (not dropped, not routed to CEC). Platform thread.
static void repeat_on_key(struct input_plugin *p, const struct moonfin_key_event *ev, int64_t logical) {
    struct repeat_state *r = &p->rep;
    if (r->interval_ms <= 0 || !r->thread_started) return;
    pthread_mutex_lock(&r->lock);
    if (ev->is_down) {
        bool from_cec = ev->device != NULL && strcmp(ev->device, "cec") == 0;
        if (!from_cec && is_repeatable(ev, logical)) {
            r->armed = true;
            r->gen++;
            r->evdev_code = ev->evdev_code;
            r->keysym = ev->keysym;
            r->logical = logical;
            r->start_ms = mono_ms();
            r->next_ms = r->start_ms + (uint64_t) r->delay_ms;
            pthread_cond_signal(&r->cond);
        } else if (r->armed) {
            // another key went down: the held one stops repeating (Android does the same)
            r->armed = false;
            r->gen++;
        }
    } else if (r->armed && r->evdev_code == ev->evdev_code) {
        r->armed = false;
        r->gen++;
    }
    pthread_mutex_unlock(&r->lock);
}

static bool on_key(void *userdata, const struct moonfin_key_event *ev, int64_t *logical_out) {
    struct input_plugin *p = userdata;
    const struct rule *r = match(p, ev->device, ev->evdev_code);
    bool drop = false;
    const char *what = "pass";
    char detail[64] = "";

    if (r != NULL) {
        switch (r->kind) {
            case RULE_KEY:
                *logical_out = r->logical;
                what = "key";
                snprintf(detail, sizeof detail, ",\"logical\":\"0x%" PRIx64 "\"", (uint64_t) r->logical);
                break;
            case RULE_DROP:
                drop = true;
                what = "drop";
                break;
            case RULE_DROP_IF_CEC:
                drop = moonfin_cec_is_open();
                what = drop ? "drop-cec-owns-keys" : "pass-cec-closed";
                break;
            case RULE_CEC:
                if (moonfin_cec_key_action(r->cec, ev->is_down, ev->device) == 0) {
                    drop = true;
                    what = "cec";
                } else {
                    what = "cec-unavailable-pass";
                }
                snprintf(detail, sizeof detail, ",\"cec\":\"%s\"", moonfin_cec_action_name(r->cec));
                break;
        }
    }

    char dev[96], line[384];
    json_escape(dev, sizeof dev, ev->device);
    snprintf(line, sizeof line,
             "{\"ev\":\"key\",\"device\":\"%s\",\"evdev\":%u,\"keysym\":\"0x%" PRIx32 "\",\"down\":%s,\"rule\":%d,"
             "\"action\":\"%s\"%s}",
             dev, ev->evdev_code, ev->keysym, ev->is_down ? "true" : "false", r != NULL ? r->line : 0, what, detail);
    moonfin_keylog(line);
    if (!drop) {
        repeat_on_key(p, ev, *logical_out);
    }
    return drop;
}

static enum plugin_init_result input_init(struct flutterpi *flutterpi, void **userdata_out) {
    struct input_plugin *p = calloc(1, sizeof *p);
    if (p == NULL) {
        return PLUGIN_INIT_RESULT_ERROR;
    }
    clock_gettime(CLOCK_MONOTONIC, &t0);
    const char *log_path = getenv("MOONFIN_KEYLOG");
    if (log_path != NULL && *log_path) {
        keylog = fopen(log_path, "a");
        if (keylog == NULL) {
            LOG("cannot open MOONFIN_KEYLOG %s: %s\n", log_path, strerror(errno));
        }
    }
    const char *path = getenv("MOONFIN_KEYMAP");
    if (path != NULL && *path) {
        snprintf(p->path, sizeof p->path, "%s", path);
    } else {
        snprintf(p->path, sizeof p->path, "%s/keymap.conf", flutterpi_get_asset_bundle_path(flutterpi));
    }
    load_keymap(p);

    struct repeat_state *r = &p->rep;
    r->delay_ms = 500;
    r->interval_ms = 50;
    r->max_ms = 30000;
    const char *rep = getenv("MOONFIN_KEY_REPEAT");
    if (rep != NULL && *rep) {
        int d = 0, i = 0;
        if (sscanf(rep, "%d,%d", &d, &i) == 2 && d >= 0 && i > 0) {
            r->delay_ms = d;
            r->interval_ms = i;
        } else {
            r->interval_ms = 0;  // "0" or anything else: off
        }
    }
    const char *rep_max = getenv("MOONFIN_KEY_REPEAT_MAX_MS");
    if (rep_max != NULL && *rep_max) r->max_ms = atoi(rep_max);
    pthread_mutex_init(&r->lock, NULL);
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&r->cond, &ca);
    pthread_condattr_destroy(&ca);
    if (r->interval_ms > 0) {
        r->thread_started = pthread_create(&r->thread, NULL, repeat_thread, p) == 0;
        LOG("key repeat after %d ms every %d ms (max %d ms)\n", r->delay_ms, r->interval_ms, r->max_ms);
    } else {
        LOG("key repeat off\n");
    }
    moonfin_key_hook_set(on_key, p);
    *userdata_out = p;
    return PLUGIN_INIT_RESULT_INITIALIZED;
}

static void input_deinit(struct flutterpi *flutterpi, void *userdata) {
    struct input_plugin *p = userdata;
    (void) flutterpi;
    moonfin_key_hook_set(NULL, NULL);
    if (p->rep.thread_started) {
        pthread_mutex_lock(&p->rep.lock);
        p->rep.quit = true;
        p->rep.armed = false;
        p->rep.gen++;
        pthread_cond_signal(&p->rep.cond);
        pthread_mutex_unlock(&p->rep.lock);
        pthread_join(p->rep.thread, NULL);
    }
    // A repeat task still queued holds p, but flutter-pi deinitializes plugins after its event loop has finished
    // (flutterpi_run), so no queued platform task runs after this point.
    free(p->rules);
    free(p);
    pthread_mutex_lock(&keylog_lock);
    if (keylog != NULL) {
        fclose(keylog);
        keylog = NULL;
    }
    pthread_mutex_unlock(&keylog_lock);
}

FLUTTERPI_PLUGIN("moonfin input", moonfin_input, input_init, input_deinit)
