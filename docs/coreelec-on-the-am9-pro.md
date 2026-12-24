# Installing CoreELEC on the AM9 Pro

[Back to the start](../README.md) · Next: [Install Moonfin](../README.md#install)

CoreELEC's own [installation guide](https://wiki.coreelec.org) is the place to start. These are the points that matter on the Ugoos AM9 Pro, as I found them.

```mermaid
flowchart LR
    A["Update Android<br>to firmware 2.2.0"] --> B["Make a<br>USB stick"] --> C["Start with the<br>Recovery button"] --> D{"Works<br>from USB?"}
    D -- "stay on the stick" --> F["Install Moonfin"]
    D -- "faster" --> E["Move to the<br>internal storage"] --> F
```

## Before you start

- [ ] A USB stick, 8 GB or more to be comfortable. Everything on it is erased.
- [ ] A USB keyboard. The remote may do nothing in the first setup screens.
- [ ] Android on the box updated to firmware **2.2.0**. CoreELEC 22 did not start on my box with an older one. The updater goes one version at a time, so run it until it finds nothing more.

> [!CAUTION]
> Once CoreELEC is on the internal storage, never install a Ugoos firmware update again. It erases CoreELEC.

## 1. Download CoreELEC

The AM9 Pro takes the image whose name ends in `Generic`:

```bash
curl -LO https://github.com/CoreELEC/CoreELEC/releases/download/22.0-Piers_rc2/CoreELEC-Amlogic-no.aarch64-22.0-Piers_rc2-Generic.img.gz
```

Check that it arrived whole. On a Mac:

```bash
shasum -a 256 CoreELEC-Amlogic-no.aarch64-22.0-Piers_rc2-Generic.img.gz
```

On Linux it is `sha256sum` and the same name. Either way it must print:

```text
461b962608e377c69aaa078f1e5f3a1029b914d29a21067848c95ccb6088ff78
```

## 2. Write it to the stick

Use [balenaEtcher](https://etcher.balena.io). It takes the `.img.gz` as it is and leaves your computer's own disk out of the list.

## 3. Tell it which box it is for

Take the stick out and put it in again, so its `COREELEC` partition appears. The box's own description file has to be copied to the top folder under the name `dtb.img`.

On a Mac:

```bash
cp /Volumes/COREELEC/device_trees/s6_s905x5_ugoos_am9_pro.dtb /Volumes/COREELEC/dtb.img
```

```bash
diskutil eject /Volumes/COREELEC
```

On Linux, with the folder where your desktop shows the stick:

```bash
cp "/media/$USER/COREELEC/device_trees/s6_s905x5_ugoos_am9_pro.dtb" "/media/$USER/COREELEC/dtb.img" && sync
```

> [!WARNING]
> This step is easy to forget, and without it the box does not start from the stick.

## 4. Start from the stick

1. Unplug the box's power.
2. Put the stick in one of the **USB-A** ports. The USB-C port does not start CoreELEC.
3. Hold the **Recovery** button on the underside while you plug the power back in. There is a second button named Maskrom, which you don't want.

After this first time the box starts from the stick whenever it is plugged in. Turn on SSH when the setup asks.

You can stop here and [install Moonfin](../README.md#install). It runs from a stick too, though a slow one makes everything start slowly.

## 5. Move it to the internal storage

> [!CAUTION]
> This removes Android's data from the box for good, and there is no choosing between the two afterwards. Keep the stick: it holds what you need to get Android back.

CoreELEC's own installer did not know this box when I did mine. I used the script in [dangerouslaser/ugoos-am9-pro-coreelec-emmc](https://github.com/dangerouslaser/ugoos-am9-pro-coreelec-emmc). Read its guide in full, and run its `--info` and `--dry-run` checks first.
