# Remote, TV and receiver

[Back to the start](../README.md) · See also: [Settings](settings.md), [Troubleshooting](troubleshooting.md#the-remote)

Moonfin takes the box's own remote over Bluetooth and over infrared, the TV's remote through HDMI-CEC, and a USB keyboard.

## The buttons

| Button | What it does |
|---|---|
| <kbd>▲</kbd> <kbd>▼</kbd> <kbd>◀</kbd> <kbd>▶</kbd> <kbd>OK</kbd> <kbd>Back</kbd> | Move, choose, go back |
| <kbd>Home</kbd> | The home screen, from anywhere, also out of a film |
| <kbd>Menu</kbd> | The options of the title you are on |
| <kbd>Play/Pause</kbd> <kbd>Stop</kbd> <kbd>Next</kbd> <kbd>Previous</kbd> | The same in the player |
| <kbd>Volume</kbd> <kbd>Mute</kbd> | Sent to the TV or receiver over HDMI-CEC |
| <kbd>Power</kbd> | Turns the TV off and puts the box to sleep |

## Sleep and wake

The behaviour is the one Kodi has on a fresh CoreELEC:

```mermaid
sequenceDiagram
    actor You
    participant B as Box
    participant Server
    participant TV
    You->>B: Power
    B->>Server: Your place in the film
    B->>TV: Off (HDMI-CEC)
    Note over B: sleeps
    You->>B: Power
    Note over B: wakes
    B->>TV: On, and show this input
```

| You do this | This happens |
|---|---|
| Press <kbd>Power</kbd> on the box's remote | The TV goes off and the box to sleep. The next press wakes both, and the TV shows the box |
| Turn the TV off with its own remote | The film stops, your place is saved, and the box goes to sleep |
| Press <kbd>Power</kbd> on the box's remote right after that | The box stays on and the TV comes back |
| Plug the box in | It wakes the TV and takes the input. Restarting only Moonfin does not |

Over infrared, the power button has to see the box to wake it. Over Bluetooth it doesn't, but CoreELEC doesn't let the Bluetooth chip wake the box. [The kernel fixes](kernel.md) change that.

> [!IMPORTANT]
> This needs HDMI-CEC turned on in the TV, and in the receiver if there is one between them. TV makers have their own names for it:
>
> | Samsung | LG | Sony |
> |---|---|---|
> | Anynet+ | Simplink | Bravia Sync |

### Keep the box awake when the TV goes off

```bash
ssh root@192.168.1.50 "echo 'MOONFIN_CEC_SLEEP_WITH_TV=0' >> /storage/moonfin/moonfin.env && systemctl restart moonfin"
```

### Have nothing to do with HDMI-CEC

The volume buttons then do nothing.

```bash
ssh root@192.168.1.50 "echo 'MOONFIN_CEC=0' >> /storage/moonfin/moonfin.env && systemctl restart moonfin"
```

[Settings](settings.md#change-a-setting) says how to take a setting out again.

## The HDMI address

HDMI-CEC finds devices by an address that says which input they are on:

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/address-dark.svg">
  <img src="images/address-light.svg" alt="The TV is 0.0.0.0. A receiver in its input 2 is 2.0.0.0. A box in input 1 of that receiver is 2.1.0.0.">
</picture>

Moonfin reads it from the TV each time and remembers the last one, for when the box starts with the TV off. This shows it:

```bash
./moonfin check
```

> [!TIP]
> If you move the box to another input while it is off, turn the TV on before the box once, so it can read the new address.

## Change what a button does

Which key does what is in [keymap.conf](../shell/keymap/keymap.conf), with a comment on each rule.

**1.** Get a copy from the box:

```bash
scp root@192.168.1.50:/storage/moonfin/current/app/keymap.conf .
```

**2.** Change it in an editor, and put it on the box:

```bash
scp keymap.conf root@192.168.1.50:/storage/moonfin/keymap.conf
```

**3.** Tell Moonfin to use it:

```bash
ssh root@192.168.1.50 "echo 'MOONFIN_KEYMAP=/storage/moonfin/keymap.conf' >> /storage/moonfin/moonfin.env && systemctl restart moonfin"
```

After a later change, step 2 and a restart are enough:

```bash
ssh root@192.168.1.50 systemctl restart moonfin
```

<details>
<summary><b>Find out what a button sends</b></summary>

Turn on the key log:

```bash
ssh root@192.168.1.50 "echo 'MOONFIN_KEYLOG=/tmp/keys.log' >> /storage/moonfin/moonfin.env && systemctl restart moonfin"
```

Follow it and press the button. Each line has the name of the key and the rule it met. <kbd>Ctrl</kbd>+<kbd>C</kbd> stops it:

```bash
ssh root@192.168.1.50 tail -f /tmp/keys.log
```

Turn it off again:

```bash
ssh root@192.168.1.50 "sed -i '/^MOONFIN_KEYLOG=/d' /storage/moonfin/moonfin.env && systemctl restart moonfin"
```

</details>
