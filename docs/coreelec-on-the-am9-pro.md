# Installing CoreELEC on the AM9 Pro

CoreELEC's own [installation guide](https://wiki.coreelec.org) is the place to start. These are the points that matter on the Ugoos AM9 Pro, as I found them.

## Before you start

Update Android on the box to firmware 2.2.0 first. CoreELEC 22 did not start on my box with an older one. The updater goes one version at a time, so run it until it finds nothing more. Once CoreELEC is on the internal storage, never install a Ugoos firmware update again, because that erases it.

## Make a USB stick

Download `CoreELEC-Amlogic-no.aarch64-22.0-Piers_rc2-Generic.img.gz` from the [CoreELEC releases](https://github.com/CoreELEC/CoreELEC/releases) and write it to a stick, for example with balenaEtcher.

Then tell it which box it is for. Open the stick's `COREELEC` partition on your computer, copy `device_trees/s6_s905x5_ugoos_am9_pro.dtb` to the top folder and name the copy `dtb.img`.

## Start from the stick

1. Unplug the box's power.
2. Put the stick in one of the USB-A ports. The USB-C port does not start CoreELEC.
3. Hold the Recovery button on the underside while you plug the power back in. There is a second button named Maskrom, which you don't want.

After this first time the box starts from the stick whenever it is plugged in.

The remote may do nothing in the first setup screens. A USB keyboard gets you through them. Turn on SSH when it asks.

You can stop here. Moonfin runs from a stick too, though a slow one makes everything start slowly.

## Move it to the internal storage

CoreELEC's own installer did not know this box when I did mine. I used the script in [dangerouslaser/ugoos-am9-pro-coreelec-emmc](https://github.com/dangerouslaser/ugoos-am9-pro-coreelec-emmc). It removes Android's data from the box for good, so there is no choosing between the two afterwards. Read its guide in full, run its `--info` and `--dry-run` checks first, and keep the stick: it holds what you need to get Android back.
