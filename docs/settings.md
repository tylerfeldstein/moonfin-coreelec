# Settings

What you see and hear is set in Moonfin itself, on the screen. This page lists the few things that are outside it.

## The file on your computer

`box.conf`, in the top folder of this repository. Git ignores it, so it stays with you.

| Name | Meaning |
|---|---|
| `BOX` | The box, as in `root@192.168.1.50` |
| `SSH_KEY` | Your key's file, if SSH does not find it by itself |

## The file on the box

`/storage/moonfin/moonfin.env`. It does not exist until you make it. Write one `NAME=value` on each line, and restart Moonfin with `systemctl restart moonfin`.

### HDMI-CEC

| Name | Default | Meaning |
|---|---|---|
| `MOONFIN_CEC` | `1` | `0` turns HDMI-CEC off |
| `MOONFIN_CEC_SLEEP_WITH_TV` | `1` | `0` keeps the box awake when the TV goes off |
| `MOONFIN_CEC_ACTIVATE_ON_START` | `1` after a start of the box | `0` stops the box from waking the TV when it starts |
| `MOONFIN_CEC_NAME` | `CoreELEC` | The name the TV shows for this input |
| `MOONFIN_CEC_PHYS` | read from the TV | The HDMI address without dots, such as `2100` |
| `MOONFIN_CEC_SLEEP_COMMAND` | `systemctl suspend` | The command that puts the box to sleep. I haven't tried another one |
| `MOONFIN_CEC_LOG` | `0` | `1` adds every HDMI-CEC message to the log |

### The remote

| Name | Default | Meaning |
|---|---|---|
| `MOONFIN_KEYMAP` | the one that comes with Moonfin | Your own [key map](remote-and-tv.md) |
| `MOONFIN_KEY_REPEAT` | `500,50` | How long to hold a key before it repeats, and the time between repeats, in milliseconds. `0` turns repeating off |
| `MOONFIN_KEYLOG` | none | A file to write each key press to |

### Playback

| Name | Default | Meaning |
|---|---|---|
| `MAML_LOG` | `info` | `debug` writes much more about playback to the log |
| `MAML_IGNORE_AUD_CAP` | not set | `1` sends every surround format untouched, whatever the TV or receiver says it takes |
| `MAML_HDMI_SETTLE_MS` | `3000` | How long to wait after the TV changed its mode before the film starts. A receiver that is slow to show a picture may need more |
| `MAML_SYNC_LEAD_US` | measured | Moves the sound against the picture, in microseconds. Meant for finding faults; use the audio delay in the player for a film |

## Where things are on the box

| Path | What it is |
|---|---|
| `/storage/moonfin/current` | The installed version |
| `/storage/moonfin/releases` | That version and the one before it |
| `/storage/moonfin/data` | Moonfin's settings, its cache, and your sign-in |
| `/storage/moonfin/moonfin.env` | Your settings from this page |
| `/storage/.config/system.d/moonfin.service` | Starts Moonfin with the box |
| `/storage/.config/system.d/kodi.service` | A link to nothing, which keeps Kodi from starting |
| `/storage/.config/logind.conf.d/10-moonfin-power-key.conf` | Leaves the power button to Moonfin |
| `/storage/moonfin-kernel` | The [kernel fixes](kernel.md), if you installed them |

Everything is on the part of CoreELEC that updates leave alone.

## Commands

| Command | What it does |
|---|---|
| `./moonfin check` | Looks at the box and your computer; changes nothing |
| `./moonfin build` | Builds for the CoreELEC version on the box |
| `./moonfin build FILE.tar` | Builds for the version in a CoreELEC update file |
| `./moonfin install` | Installs the last build and starts it |
| `./moonfin remove` | Removes Moonfin and starts Kodi |
| `./moonfin log` | Follows the log |
| `./moonfin test` | Runs the tests on your computer |
| `./moonfin kernel build`, `install`, `remove` | The same for the [kernel fixes](kernel.md) |
