# Settings by command

[Back to the start](../README.md) · See also: [The settings page](settings-page.md), [Remote, TV and receiver](remote-and-tv.md), [Picture and sound](picture-and-sound.md)

What you see and hear is set in Moonfin itself, on the screen. The rest is easiest on [the settings page](settings-page.md), from your phone. This page is for those who prefer commands, and for the few settings the page doesn't have.

## Change a setting

The settings on the box are in a file, `/storage/moonfin/moonfin.env`, with one `NAME=value` on each line. It does not exist until you make it. These commands add a line, show the file and take a line out, with `MAML_LOG` as the example.

Add it and restart Moonfin:

```bash
ssh root@192.168.1.50 "echo 'MAML_LOG=debug' >> /storage/moonfin/moonfin.env && systemctl restart moonfin"
```

See what is set:

```bash
ssh root@192.168.1.50 cat /storage/moonfin/moonfin.env
```

Take it out and restart Moonfin:

```bash
ssh root@192.168.1.50 "sed -i '/^MAML_LOG=/d' /storage/moonfin/moonfin.env && systemctl restart moonfin"
```

To change several at once, edit the file on the box. <kbd>Ctrl</kbd>+<kbd>O</kbd> and <kbd>Enter</kbd> save it, <kbd>Ctrl</kbd>+<kbd>X</kbd> leaves:

```bash
ssh -t root@192.168.1.50 nano /storage/moonfin/moonfin.env
```

> [!NOTE]
> A restart of Moonfin stops what is playing. It takes a few seconds, and the TV stays on.

## Every setting

### HDMI-CEC

| Name | Default | Meaning |
|---|---|---|
| `MOONFIN_CEC` | `1` | `0` turns HDMI-CEC off |
| `MOONFIN_CEC_SLEEP_WITH_TV` | `1` | `0` keeps the box awake when the TV goes off |
| `MOONFIN_CEC_WAKE_BY_RECEIVER` | `0` | `1` lets a receiver wake the box too: when you choose the box on it, and each time it turns on with that input. Without the [kernel fixes](kernel.md) it always does |
| `MOONFIN_CEC_ACTIVATE_ON_START` | `0` | `1` turns the TV on and takes its input each time Moonfin starts |
| `MOONFIN_CEC_NAME` | `CoreELEC` | The name the TV shows for this input |
| `MOONFIN_CEC_PHYS` | read from the TV | The [HDMI address](remote-and-tv.md#the-hdmi-address) without dots, such as `2100` |
| `MOONFIN_CEC_SLEEP_COMMAND` | `systemctl suspend` | The command that puts the box to sleep. I haven't tried another one |
| `MOONFIN_CEC_LOG` | `0` | `1` adds every HDMI-CEC message to the log |

### The remote

| Name | Default | Meaning |
|---|---|---|
| `MOONFIN_KEYMAP` | the one that comes with Moonfin | Your own [key map](remote-and-tv.md#change-what-a-button-does) |
| `MOONFIN_KEY_REPEAT` | `500,50` | How long to hold a key before it repeats, and the time between repeats, in milliseconds. `0` turns repeating off |
| `MOONFIN_KEYLOG` | none | A file to write each key press to |

### Playback

| Name | Default | Meaning |
|---|---|---|
| `MAML_LOG` | `info` | `debug` writes much more about playback to the log |
| `MAML_IGNORE_AUD_CAP` | not set | `1` sends every surround format untouched, whatever the TV or receiver says it takes |
| `MAML_HDMI_SETTLE_MS` | `3000` | How long to wait after the TV changed its mode before the film starts. A receiver that is slow to show a picture may need more |
| `MAML_SYNC_LEAD_US` | measured | Moves the sound against the picture, in microseconds. Meant for finding faults; use the audio delay in the player for a film |

## The file on your computer

`box.conf`, in the top folder of this repository. Git ignores it, so it stays with you.

| Name | Meaning |
|---|---|
| `BOX` | The box, as in `root@192.168.1.50` |
| `SSH_KEY` | Your key's file, if SSH does not find it by itself |

```ini
BOX=root@192.168.1.50
SSH_KEY=~/.ssh/id_ed25519
```

## Where things are on the box

Everything is on the part of CoreELEC that updates leave alone.

```text
/storage
├── moonfin
│   ├── current              the installed version (a link into releases)
│   ├── releases             that version and the one before it
│   ├── data                 Moonfin's settings, its cache, and your sign-in
│   ├── moonfin.env          the settings on this page
│   ├── web-password         the settings page's own password, if you chose one
│   └── keymap.conf          your own key map, if you made one
├── moonfin-kernel           the kernel fixes, if you installed them
└── .config
    ├── dovi.ko              the Dolby Vision module, if you have one
    ├── system.d
    │   ├── moonfin.service  starts Moonfin with the box
    │   ├── moonfin-web.socket    the address of the settings page
    │   ├── moonfin-web.service   starts it when somebody opens it
    │   └── kodi.service     a link to nothing, which keeps Kodi from starting
    └── logind.conf.d
        └── 10-moonfin-power-key.conf   leaves the power button to Moonfin
```

> [!WARNING]
> `data` holds your sign-in, and `web-password` is a password. Don't post them or put them in an issue.

The commands of `./moonfin` are in the [README](../README.md#every-command).
