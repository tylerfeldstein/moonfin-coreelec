# Dolby Vision

CoreELEC needs a kernel module named `dovi.ko` to send Dolby Vision to the TV. The module is Dolby's and may not be passed on, so CoreELEC does not include it, and neither do I. Please don't ask for it in an issue here or post links to it.

## Without the module

Titles with an HDR10 base layer play as HDR10, and that is nearly every Dolby Vision disc and many downloads. A title that has only Dolby Vision (profile 5, which streaming services use) has no such layer, and its colours will be wrong.

## With the module

If you have a module that fits CoreELEC 22 on your box, put it here:

```text
/storage/.config/dovi.ko
```

Restart the box. CoreELEC loads the module when it starts, before Moonfin. To see whether it did:

```bash
ssh root@192.168.1.50 'lsmod | grep dovi'
```

There is nothing to set in Moonfin. Play a Dolby Vision title and look at the TV, which normally shows a Dolby Vision mark when the format arrives.

The CoreELEC [forum](https://discourse.coreelec.org) is where the state of Dolby Vision on each chip is discussed.

## Two layers

UHD Blu-rays with Dolby Vision (profile 7) have a second video layer. Moonfin sends both layers to the box, which puts them together when the module supports it. CoreELEC's drivers have faults that show up with these titles: the picture may go black or lose the second layer after you jump to another place. [The kernel fixes](kernel.md) repair the ones I found.
