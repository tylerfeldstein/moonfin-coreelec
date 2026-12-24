// SPDX-License-Identifier: MIT
//
// Calls between the Moonfin plugins compiled into flutter-pi (shell/plugin/*.c). Internal to the shell.

#ifndef MOONFIN_SHELL_PLUGIN_H
#define MOONFIN_SHELL_PLUGIN_H

#include <stdbool.h>
#include <stdint.h>

// HDMI-CEC actions the key map can route a key to (cec_plugin.c).
enum moonfin_cec_action {
    MOONFIN_CEC_POWER,        // the TV to standby and the box to sleep
    MOONFIN_CEC_ACTIVATE,     // active source, TV and AVR on
    MOONFIN_CEC_STANDBY,      // TV and AVR to standby
    MOONFIN_CEC_VOLUME_UP,    // to the audio system (the AV receiver); repeats while held
    MOONFIN_CEC_VOLUME_DOWN,
    MOONFIN_CEC_MUTE,         // toggle mute on the audio system
};

// True once libcec has opened the adapter and registered on the bus.
bool moonfin_cec_is_open(void);

// Queue a CEC action for a key edge. `device` is the input device's name (IR presses never mean "held").
// Returns 0, or ENODEV when CEC is not open (the key then goes to the app instead).
int moonfin_cec_key_action(enum moonfin_cec_action action, bool is_down, const char *device);

// Name of the action, for logs.
const char *moonfin_cec_action_name(enum moonfin_cec_action action);

// Write one line of the key log (MOONFIN_KEYLOG), if enabled. Any thread.
void moonfin_keylog(const char *json_line);

#endif
