# The kernel fixes

[Back to the start](../README.md) · See also: [Dolby Vision](dolby-vision.md), [Updating](updating.md)

> [!NOTE]
> This part is optional. Moonfin runs on CoreELEC's own kernel, and titles with one video layer play well with it.

I found a few faults in CoreELEC's kernel and drivers while testing, and sent the repairs to CoreELEC. Until they are part of a CoreELEC release, you can build and install them from here.

## What they repair

| What you see | The fix | At CoreELEC |
|---|---|---|
| After a jump in a title with two Dolby Vision layers, the picture stays black until you jump again | [media_modules-0001](../kernel/patches/media_modules-0001-refresh-the-slave-write-pointer.patch) | [media_modules-aml, pull request 18](https://github.com/CoreELEC/media_modules-aml/pull/18) |
| At some jumps the second layer goes off and on again | [media_modules-0002](../kernel/patches/media_modules-0002-first-picture-dual-layer.patch) | [media_modules-aml, pull request 19](https://github.com/CoreELEC/media_modules-aml/pull/19) |
| The picture goes black for about a second at a jump | [common_drivers-0001](../kernel/patches/common_drivers-0001-hold-both-layers.patch) | [common_drivers, pull request 73](https://github.com/CoreELEC/common_drivers/pull/73) |
| Pictures are shown without their second layer, or with the one of another picture | [common_drivers-0002](../kernel/patches/common_drivers-0002-pair-the-layers.patch) | [common_drivers, pull request 74](https://github.com/CoreELEC/common_drivers/pull/74) |
| The box can crash when the TV or receiver goes off and on | [common_drivers-0003](../kernel/patches/common_drivers-0003-lock-before-the-display-reset.patch), by scm2ejm | [common_drivers, pull request 72](https://github.com/CoreELEC/common_drivers/pull/72), merged on 24 December 2026 |
| A Bluetooth remote can't wake the box, and after a long sleep it may not come back until the box is unplugged | [bluez-0001](../kernel/patches/bluez-0001-let-a-broadcom-chip-wake-the-host.patch), [linux-0001](../kernel/patches/linux-0001-bluetooth-finish-the-disconnect-before-a-sleep.patch), [common_drivers-0004](../kernel/patches/common_drivers-0004-no-power-key-after-a-bluetooth-wake.patch), and one kernel option turned off | [CoreELEC, pull request 448](https://github.com/CoreELEC/CoreELEC/pull/448), and [common_drivers, pull request 75](https://github.com/CoreELEC/common_drivers/pull/75) |
| The box turns itself on again seconds after you turned it off with a Bluetooth remote | [linux-0002](../kernel/patches/linux-0002-bluetooth-disconnect-a-device-that-comes-back.patch) | [CoreELEC, pull request 448](https://github.com/CoreELEC/CoreELEC/pull/448) |

<details>
<summary><b>More about the Bluetooth fixes</b></summary>

The Bluetooth fixes work together. CoreELEC never sets up the Bluetooth chip to wake the box; with the fixes it does. Before a sleep the box disconnects the remote, and the chip keeps listening for it at low power. A button press then wakes the box. I tested this with the remote of an AM9 Pro, whose power firmware listens to the Bluetooth chip. On another box the firmware may not.

The remote of the AM9 Pro often connects again within half a second, while the box is still going to sleep. Its connection then stayed open, and anything the remote sent over it woke the box. It sends its battery level by itself, even when nobody asked for it, and so the box turned itself and the TV on again after 5 to 25 seconds. Before it sleeps, the box now waits a second and a half to see whether the remote comes back, and disconnects it again until it stays away. In a test that took two rounds.

I tried leaving the remote connected instead. The chip then reports on the encrypted connection about every 30 seconds, and the first report woke the box. I think those reports are also why Bluetooth sometimes stopped working after a night of sleep, because nobody reads them while the box is asleep. That took several hours to show up, so I can't be sure yet that it is gone.

</details>

> [!TIP]
> Look at the pull requests before you start. If your CoreELEC version already has the fixes, you don't need this, and the build will stop because a patch no longer fits.

## Before you install

> [!WARNING]
> This replaces the kernel the box starts with. The installer keeps CoreELEC's kernel on the box, but if the new one does not start, you can't reach the box over SSH to put it back. Have a CoreELEC USB stick for your box at hand. [If the box does not start](#if-the-box-does-not-start) says what to do with it.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/flash-dark.svg">
  <img src="images/flash-light.svg" alt="The boot partition holds kernel.img with the fixes, which starts, and kernel.stock, CoreELEC's own. The remove command or a start from a USB stick puts CoreELEC's kernel back.">
</picture>

My Ugoos AM9 Pro has been running the kernel from this repository since 24 December 2026, installed with the commands below, on the nightly of that day. The picture and restart fixes ran there for longer, in a kernel I built by hand. The Bluetooth part is new.

## Build

Build Moonfin first, because the kernel build uses what it fetched from the box. Then:

```bash
./moonfin kernel build
```

It downloads the kernel and the drivers at the exact versions your CoreELEC was made from, and builds them twice: once without the fixes and once with. It compares the two, and stops if a fix changed something the box's other drivers depend on. That took about 5 minutes on my Mac (Apple M3 Max).

## Install

```bash
./moonfin kernel install
```

The installer first checks that the kernel on the box is the one your build started from, and stops without changing anything if not. Restart the box when it is done:

```bash
ssh root@192.168.1.50 reboot
```

## Undo

```bash
./moonfin kernel remove
```

```bash
ssh root@192.168.1.50 reboot
```

CoreELEC's own kernel and drivers are back.

## If the box does not start

1. Start the box from a CoreELEC USB stick, as when you [installed it](coreelec-on-the-am9-pro.md#4-start-from-the-stick).
2. Sign in with SSH:

   ```bash
   ssh root@192.168.1.50
   ```

   The internal storage's boot partition is called `CE_FLASH` if you used the script this guide names. Mount it and put CoreELEC's kernel back:

   ```bash
   mkdir -p /tmp/flash
   ```

   ```bash
   mount LABEL=CE_FLASH /tmp/flash
   ```

   ```bash
   cp /tmp/flash/kernel.stock /tmp/flash/kernel.img && md5sum /tmp/flash/kernel.img | sed 's|/.*|target/KERNEL|' > /tmp/flash/kernel.img.md5 && umount /tmp/flash
   ```

3. Take the stick out and restart:

   ```bash
   reboot
   ```

If CoreELEC runs from a stick or a card, put that in your computer instead. In its `COREELEC` partition, copy `kernel.stock` over `kernel.img` and delete `kernel.img.md5`.

> [!NOTE]
> I haven't had to do this, so go through it slowly and check each step.

## What is changed on the box

| Path | What happens to it |
|---|---|
| `/flash/kernel.img`, `kernel.img.md5` | Replaced by the kernel with the fixes |
| `/flash/kernel.stock` | CoreELEC's own kernel, added |
| `/flash/cfgload` | The script that starts the kernel gets one more line |
| `/storage/moonfin-kernel` | Three drivers, the program that starts the Bluetooth chip (`hciattach`), and a copy of every file that was replaced |
| `/storage/.cache/kernel-overlays/50-moonfin-decoder.conf` | Tells CoreELEC to use the drivers |
| `/storage/.config/system.d/brcmfmac_sdio-firmware-aml.service.d/moonfin.conf` | Tells CoreELEC to use the program |

The line in `cfgload` makes the box use `kernel.stock` for a single start when you ask for it. That is a way to compare the two kernels, and the next restart takes the new one again:

```bash
ssh root@192.168.1.50 systemctl reboot --reboot-argument=ffv_reboot
```

> [!IMPORTANT]
> A CoreELEC update brings its own kernel and so removes this one. Run `./moonfin kernel remove` before you update, to take the old drivers out too.
