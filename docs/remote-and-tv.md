# Remote, TV and receiver

## The buttons

Moonfin takes the box's own remote over Bluetooth and over infrared, the TV's remote through HDMI-CEC, and a USB keyboard.

| Button | What it does |
|---|---|
| Arrows, OK, Back | Move, choose, go back |
| Home | The home screen, from anywhere, also out of a film |
| Menu | The options of the title you are on |
| Play/Pause, Stop, Next, Previous | The same in the player |
| Volume, Mute | Sent to the TV or receiver over HDMI-CEC |
| Power | Turns the TV off and puts the box to sleep |

Which key does what is in [keymap.conf](../shell/keymap/keymap.conf), with a comment on each line. To change a button, copy that file to `/storage/moonfin/keymap.conf` on the box, change the copy, and name it in `/storage/moonfin/moonfin.env`:

```text
MOONFIN_KEYMAP=/storage/moonfin/keymap.conf
```

Restart Moonfin to read it: `systemctl restart moonfin`.

If a button does nothing, add `MOONFIN_KEYLOG=/tmp/keys.log` to the same file, restart Moonfin and press the button. The log shows the name of the key and the rule it met.

## Sleep and wake

The behaviour is the one Kodi has on a fresh CoreELEC:

- The power button turns the TV off and puts the box to sleep. The next press wakes both, and the TV switches to the box.
- Over infrared, the power button has to see the box to wake it. Over Bluetooth it doesn't, but CoreELEC doesn't let the Bluetooth chip wake the box. [The kernel fixes](kernel.md) change that.
- When you turn the TV off with its own remote, the film stops, your place is saved, and the box goes to sleep. If you press the power button on the box's remote right after that, the box stays on and the TV comes back.
- When the box starts, it wakes the TV and takes the input. Restarting only Moonfin does not.

This needs HDMI-CEC turned on in the TV, and in the receiver if there is one between them. TV makers have their own names for it, such as Anynet+, Simplink or Bravia Sync.

If you want the box to stay awake when the TV goes off, set `MOONFIN_CEC_SLEEP_WITH_TV=0`. To have nothing to do with HDMI-CEC at all, set `MOONFIN_CEC=0`; the volume buttons then do nothing. Both go into `/storage/moonfin/moonfin.env` ([Settings](settings.md)).

## The HDMI address

HDMI-CEC finds devices by an address that says which input they are on, for example 2.1.0.0 for a box in input 1 of a receiver that is in input 2 of the TV. Moonfin reads it from the TV each time and remembers the last one, for when the box starts with the TV off. `./moonfin check` shows it.

If you move the box to another input while it is off, turn the TV on before the box once, so it can read the new address.
