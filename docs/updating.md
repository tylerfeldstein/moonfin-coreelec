# Updating

[Back to the start](../README.md) · See also: [Troubleshooting](troubleshooting.md), [The kernel fixes](kernel.md)

| You want to update | Go to |
|---|---|
| Moonfin, or anything else in this repository | [This repository](#this-repository) |
| CoreELEC | [CoreELEC](#coreelec) |
| Nothing, but Moonfin stopped starting one morning | [Nightlies](#nightlies) |

## This repository

Your settings and your sign-in stay.

```bash
git pull
```

```bash
./moonfin build
```

```bash
./moonfin install
```

### Go back to the version before

The install keeps the version before it on the box. This lists both, newest first:

```bash
ssh root@192.168.1.50 ls -t /storage/moonfin/releases
```

Point `current` at the second one, with the name you found in place of `0123456789ab`:

```bash
ssh root@192.168.1.50 "ln -sfn releases/0123456789ab /storage/moonfin/current && systemctl restart moonfin"
```

> [!NOTE]
> This only helps while CoreELEC is still the version that release was built for.

## CoreELEC

Moonfin is linked to CoreELEC's own libraries, such as FFmpeg. A CoreELEC update can replace them with versions the old build does not fit, and Moonfin then does not start. So a CoreELEC update and a new Moonfin build belong together:

```mermaid
flowchart LR
    A["Download the<br>update file"] --> B["Build Moonfin<br>from it"] --> C{"Kernel fixes<br>installed?"}
    C -- yes --> D["Remove them"] --> E["Update<br>the box"]
    C -- no --> E
    E --> F["Install<br>Moonfin"] --> G["Kernel fixes<br>again, if you<br>want them"]
```

Building first keeps the TV usable while you do it.

**1.** Download the update file from the [releases page](https://github.com/CoreELEC/CoreELEC/releases). For the AM9 Pro it is the `Amlogic-no` file that ends in `.tar`. For example:

```bash
curl -LO https://github.com/CoreELEC/CoreELEC/releases/download/22.0-Piers_rc2/CoreELEC-Amlogic-no.aarch64-22.0-Piers_rc2.tar
```

**2.** Build Moonfin for that version. This needs only the file, not the box:

```bash
./moonfin build CoreELEC-Amlogic-no.aarch64-22.0-Piers_rc2.tar
```

It is quicker than the first build, because Flutter and most of the downloads are already there.

**3.** If you installed the kernel fixes, take them out:

```bash
./moonfin kernel remove
```

**4.** Copy the file to the box and restart it. CoreELEC installs the update while it starts. If you want a way back to your settings, [make a backup](settings-page.md#make-a-backup) first.

```bash
scp CoreELEC-Amlogic-no.aarch64-22.0-Piers_rc2.tar root@192.168.1.50:/storage/.update/
```

```bash
ssh root@192.168.1.50 reboot
```

**5.** When the box answers again, install Moonfin. The TV may stay black until then:

```bash
./moonfin install
```

**6.** If you want the kernel fixes, look at [whether CoreELEC has them by now](kernel.md#what-they-repair), then build and install them again:

```bash
./moonfin kernel build
```

```bash
./moonfin kernel install
```

```bash
ssh root@192.168.1.50 reboot
```

> [!TIP]
> You can't mix the versions up. `./moonfin install` compares them and refuses a build that was made for another CoreELEC.

### From the settings page

**Updates** on the [settings page](settings-page.md) can download a version and install it too. Choose a channel, then one under **Available Versions**. Build Moonfin for exactly that version first, as in steps 1 to 3, or the TV stays black until you have.

<img src="images/settings-updates.png" alt="The section Updates with the channel and the button Available Versions.">

## Nightlies

A nightly CoreELEC looks for a newer one almost every day and installs it at the next restart. I found no setting on the box that stops it. One morning Moonfin may simply not start, and it has to be built again:

```bash
./moonfin build
```

```bash
./moonfin install
```

That is why this guide recommends a release.
