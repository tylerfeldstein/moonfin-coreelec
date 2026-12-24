# Dolby Vision

[Back to the start](../README.md) · See also: [Picture and sound](picture-and-sound.md), [The kernel fixes](kernel.md)

CoreELEC needs a kernel module named `dovi.ko` to send Dolby Vision to the TV. What you see depends on whether the box has it:

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/layers-dark.svg">
  <img src="images/layers-light.svg" alt="A Dolby Vision title has a base layer, data for every scene, and with profile 7 a second layer. With dovi.ko they become Dolby Vision on the TV. Without it only the base layer is used, and the TV gets HDR10.">
</picture>

> [!IMPORTANT]
> The module is Dolby's and may not be passed on, so CoreELEC does not include it, and neither do I. Please don't ask for it in an issue here or post links to it.

## What you get

| Profile | Where it is used | Without the module | With the module |
|---|---|---|---|
| **5** | Streaming services | Wrong colours: there is no HDR10 layer in it | Dolby Vision |
| **7** | UHD Blu-ray, two layers | HDR10 | Dolby Vision, both layers if the module supports it |
| **8.1** | Many downloads | HDR10 | Dolby Vision |

## Add the module

If you have a module that fits CoreELEC 22 on your box, copy it there. From the folder it is in, on your computer:

```bash
scp dovi.ko root@192.168.1.50:/storage/.config/dovi.ko
```

CoreELEC loads it when it starts, before Moonfin, so restart the box:

```bash
ssh root@192.168.1.50 reboot
```

After a minute, see whether it was loaded:

```bash
ssh root@192.168.1.50 'lsmod | grep dovi'
```

A line that begins with `dovi` means yes. No answer means that it was not, often because it was made for another kernel.

There is nothing to set in Moonfin. Play a Dolby Vision title and look at the TV, which normally shows a Dolby Vision mark when the format arrives.

The CoreELEC [forum](https://discourse.coreelec.org) is where the state of Dolby Vision on each chip is discussed.

## Take it out again

```bash
ssh root@192.168.1.50 'rm /storage/.config/dovi.ko && reboot'
```

## Two layers

UHD Blu-rays with Dolby Vision (profile 7) have a second video layer. Moonfin sends both layers to the box, which puts them together when the module supports it.

CoreELEC's drivers have faults that show up with these titles: the picture may go black or lose the second layer after you jump to another place. [The kernel fixes](kernel.md) repair the ones I found.
