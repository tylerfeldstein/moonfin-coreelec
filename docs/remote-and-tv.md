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

The box turns the TV on and takes its input only when you use the box itself:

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
| Choose the box's input on the TV | The TV shows it. If it was asleep, it wakes up |
| Turn the TV on with its own remote | If the TV comes up on the box's input, the box wakes up too. On anything else it stays asleep. Without [the kernel fixes](kernel.md) it may wake then too, but it leaves the TV alone |
| Go from the box to live TV, an app or another input | The box leaves the TV alone |
| Plug the box in, or restart it | It starts quietly and leaves the TV alone |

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

### Let the receiver wake the box

If you switch inputs on the receiver and not on the TV, the box sleeps on when you choose it there. It would otherwise also start each time the receiver is turned on with that input, even if you want to watch something else. To let the receiver wake it:

```bash
ssh root@192.168.1.50 "echo 'MOONFIN_CEC_WAKE_BY_RECEIVER=1' >> /storage/moonfin/moonfin.env && systemctl restart moonfin"
```

On the settings page this is **A receiver may wake the box**. It only makes a difference with the [kernel fixes](kernel.md); without them the receiver always wakes the box.

### Have nothing to do with HDMI-CEC

The volume buttons then do nothing.

```bash
ssh root@192.168.1.50 "echo 'MOONFIN_CEC=0' >> /storage/moonfin/moonfin.env && systemctl restart moonfin"
```

[Settings](settings.md#change-a-setting) says how to take a setting out again.

<details>
<summary><b>Why the box doesn't take the TV by itself</b></summary>

On the morning of 27 December 2026 I turned the TV on with its own remote. The box started too, and when I went to live TV, it took the TV back a second later. The TV's log and a few tests with the box asleep showed three separate faults:

| What happened | Why | Fixed in |
|---|---|---|
| The box woke although the TV hadn't selected it | The firmware that runs while the box sleeps wakes it when the TV selects its HDMI address. That is right, but it also does so when a receiver only reports which of its inputs is on. If the box was started while the TV showed something else, it also had the TV's address instead of its own | The kernel tells the firmware the right address, and goes back to sleep if it wasn't the TV that selected the box: [common_drivers, pull request 81](https://github.com/CoreELEC/common_drivers/pull/81), [common_drivers-0010](../kernel/patches/common_drivers-0010-let-only-the-tv-wake-the-box.patch) and [linux-0003](../kernel/patches/linux-0003-psci-suspend-again-after-a-wake.patch), three of the [kernel fixes](kernel.md) |
| It then told the TV to turn on and show it | Moonfin did that after every wake, no matter what woke the box | [cec_plugin.c](../shell/plugin/cec_plugin.c). It now asks the kernel what woke the box |
| It took the TV back from live TV | libcec has a mode of its own for each TV maker. For an LG TV it poses as an LG product, and since version 8.1 it ignores what the TV shows for 30 seconds after it was turned on, and announces the box again. Others [have reported it too](https://github.com/Pulse-Eight/libcec/issues/755) | libcec: [it speaks plain HDMI-CEC to every TV now](../shell/libcec/patches/0001-speak-plain-hdmi-cec.patch) |

The tests for that turned up a fourth fault. Once, the TV was turned off and the box stayed on. All HDMI-CEC devices share one line, and the kernel's driver sometimes began to send while the TV was still sending. The box could then miss the TV's message: with both of them sending all the time, it missed 3 of 60. The driver now waits until the line is free, as the specification asks (CEC 9): [common_drivers, pull request 78](https://github.com/CoreELEC/common_drivers/pull/78).

A fifth one was there with CoreELEC's own driver too. Going to sleep takes a few seconds: Moonfin closes the film, the system prepares, and only then does the firmware listen to the TV. If you turned the TV off and on again and chose the box in that time, it received the message and went to sleep all the same. The TV then showed an input without a picture until you chose it again. Now it stays awake and answers the TV: [cec_plugin.c](../shell/plugin/cec_plugin.c) looks after the first seconds, and [common_drivers, pull request 80](https://github.com/CoreELEC/common_drivers/pull/80) after the rest.

The sixth was found by Portisch of CoreELEC, who tried the fix for the first one. The firmware and the kernel take turns with the HDMI-CEC chip, and each set it up from the beginning. What the TV said just then was thrown away, although the chip had received it. If you turned the TV off in that moment, the box stayed on. The driver now reads the message first: [common_drivers, pull request 82](https://github.com/CoreELEC/common_drivers/pull/82). About 0.2 seconds are left in which the firmware starts and nobody listens.

The seventh was a mistake of mine in the fix for the first one, and Portisch found it as well. After a report from a receiver the box listens for three seconds, in case the TV wants it. It only listened for the TV. If you pressed the power key on the TV's remote in that time, the box slept on, and the key press waited until the next wake and switched the box off again then. Now the key wakes the box in those three seconds too, and is used up by that.

The eighth was in the volume. If you chose the box on the TV while the receiver was already on, the volume buttons did nothing. libcec sends them to the receiver only if it knows of one, and it knew of one only after the receiver had sent something. Until then they went to the TV, and an LG TV refuses them. Now libcec asks whether there is a receiver, and without one the buttons still go to the TV: [libcec](../shell/libcec/patches/0003-look-for-the-audio-system.patch).

What the box does now, message by message. The last column is the section of the HDMI-CEC specification, which is Supplement 1 of the HDMI specification 1.3:

| Message | The box | Section |
|---|---|---|
| You use the box's remote or button | Sends Image View On and Active Source: the TV turns on and shows it | CEC 13.1, One Touch Play |
| The TV sends Set Stream Path for the box | Wakes up if it sleeps, stays awake if it is just going to sleep, and answers with Active Source, once | CEC 13.2 |
| The TV sends Request Active Source | Answers with Active Source if it is the one being shown | CEC 13.2 |
| A receiver sends Routing Change or Routing Information | Doesn't answer, and sleeps on, unless you [let the receiver wake it](#let-the-receiver-wake-the-box). It listens for three seconds first, because the TV sends Set Stream Path if it wants the box, and wakes up for that or for the power key. If the route leads away from the box, it knows that it isn't shown any more | CEC 13.2 |
| The TV or another player sends Active Source | Doesn't answer, and knows that it isn't shown any more | CEC 13.2 |
| Anybody asks for its power status, address or maker | Tells the truth, also while it sleeps | CEC 13.5, 13.8 and 13.13 |
| It wants to send something itself | Waits until no other device is sending | CEC 9 |
| Private commands of a TV maker | Never sends any. They are only for devices of the same maker | CEC 13.8 |

> [!NOTE]
> A TV that comes up on the box's input selects it, just as if you had chosen the input yourself. The box can't tell the two apart, so it wakes up. Some TVs come up on the last HDMI input even if an app was open when you turned them off. My LG TV does. Its log shows that it selects the input before the box is awake, so only a setting on the TV can change that.

After a complete power off, which is not the same as sleep, only the remote or the box's button starts it.

</details>

### Let the box take the TV when it starts

This is what Kodi does on CoreELEC:

```bash
ssh root@192.168.1.50 "echo 'MOONFIN_CEC_ACTIVATE_ON_START=1' >> /storage/moonfin/moonfin.env && systemctl restart moonfin"
```

It then also happens each time Moonfin is restarted.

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
