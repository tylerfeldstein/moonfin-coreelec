# Troubleshooting

[Back to the start](../README.md) · See also: [Settings](settings.md), [Updating](updating.md)

| What you see | Go to |
|---|---|
| "cannot reach the box" | [check or install cannot reach the box](#check-or-install-cannot-reach-the-box) |
| The build ends with an error | [The build stops](#the-build-stops) |
| No picture at all | [The TV stays black](#the-tv-stays-black) |
| Moonfin works, films don't | [A film does not start, or has the wrong picture](#a-film-does-not-start-or-has-the-wrong-picture) |
| A channel freezes or ends | [A live channel stops](#a-live-channel-stops) |
| Picture without sound | [No sound](#no-sound) |
| Buttons do nothing | [The remote](#the-remote) |
| The settings page doesn't open | [When it doesn't work](settings-page.md#when-it-doesnt-work) |
| The box turns itself on again | [The box does not stay asleep](#the-box-does-not-stay-asleep) |

Moonfin writes what it does to the box's log. This follows it from your computer, and <kbd>Ctrl</kbd>+<kbd>C</kbd> stops it:

```bash
./moonfin log
```

To put the last half hour in a file instead:

```bash
ssh root@192.168.1.50 'journalctl -u moonfin --since "-30 min" --no-pager' > moonfin.log
```

## check or install cannot reach the box

`./moonfin check` signs in with a key and never asks for a password. See what SSH itself says:

```bash
ssh root@192.168.1.50 uptime
```

| Answer | What to do |
|---|---|
| It asks for a password | The key is not on the box yet: `ssh-copy-id root@192.168.1.50` |
| "Connection timed out" or "No route to host" | The box is asleep, or has a new address. Wake it, and look at the address in your router |
| "Connection refused" | SSH is off. Turn it on in the CoreELEC settings, under Services |
| "REMOTE HOST IDENTIFICATION HAS CHANGED" | You installed CoreELEC again. Make SSH forget the old one: `ssh-keygen -R 192.168.1.50` |

## The build stops

| Message | What to do |
|---|---|
| "Docker is not running" | Start Docker Desktop, or on Linux `sudo systemctl start docker` |
| "this Docker runs on x86_64" | The build needs an ARM64 computer. There is no way around it for now |
| "could not fetch", or "is not the file the recipe names" | A download failed or came damaged. Start the build again; it keeps what it already has |
| "patch does not apply" | One of the projects this builds on has changed in a way the patches don't expect. That should only happen if you changed `versions.lock` |
| "Killed", or it ran out of memory | Give Docker 8 GB in its settings if you can |
| "the container moonfin-build belongs to another folder" | This folder was moved, or you have two copies of it. Remove the container with `docker rm -f moonfin-build` and build again |

To start over completely, remove the container and the folder, and build again:

```bash
docker rm -f moonfin-build
```

```bash
rm -rf build
```

## The TV stays black

1. Look at whether Moonfin runs:

   ```bash
   ssh root@192.168.1.50 systemctl status moonfin
   ```

2. If it starts again and again, look at the log. A line with "error while loading shared libraries" or "symbol lookup error" means that CoreELEC was updated after the build. [Build and install again](updating.md#nightlies).
3. If the log says "no 2160p60hz", the TV or receiver does not offer 4K at 60 Hz on that input. Many TVs have a setting for each HDMI input, called something like Enhanced, Deep Colour or UHD Colour, and some receivers have one too. Use a cable that is rated for 18 Gbps.
4. This gets you back to Kodi in the meantime:

   ```bash
   ./moonfin remove
   ```

## A film does not start, or has the wrong picture

- **Dolby Vision plays as HDR10:** the box has no Dolby Vision module, or the module did not load. See [Dolby Vision](dolby-vision.md).
- **The picture is black for a second or two when a film starts or ends:** the TV is changing its refresh rate. That is normal.
- **The picture goes black after a jump, in a film with two Dolby Vision layers:** see [the kernel fixes](kernel.md).
- **The server is converting:** look at the server's dashboard during the film. [Picture and sound](picture-and-sound.md) says what the box takes.

## A live channel stops

Look at the last messages about it on the box:

```bash
ssh root@192.168.1.50 'journalctl -u moonfin --since "-10 min" --no-pager' | grep -E "live:|HTTP error|timed out"
```

| In the log | Meaning |
|---|---|
| `live:` | The server went over to another source for the channel. The player [follows by itself](picture-and-sound.md#live-tv) |
| `HTTP error` or `Connection timed out` | The server stopped sending, and its own log says why |

## No sound

Look at the log when the film starts. It names the format Moonfin sends. If that is TrueHD, DTS or another format your TV or receiver can't decode, it is giving Moonfin a wrong list of what it takes. Please open an issue with those lines, and choose another audio track for the time being.

If you have sound with some films but not with others right after you changed a cable or a setting on the receiver, turn the TV and the receiver off and on, so the box reads the list again.

## The remote

- **Nothing happens over Bluetooth:** pair the remote on [the settings page](settings-page.md#pair-a-remote-or-headphones). If it is in the list already, choose **Delete** first and pair it again.

- **It works, but stops after the box slept for hours:** see [the kernel fixes](kernel.md). Until then, unplugging the box brings it back.
- **The volume or power button does nothing on the TV:** HDMI-CEC is off in the TV or receiver, or the box has a wrong address. See [Remote, TV and receiver](remote-and-tv.md).

## The box does not stay asleep

Wake it, or let it wake by itself, and ask what woke it:

```bash
ssh root@192.168.1.50 head -1 /sys/class/meson_pm/suspend_reason
```

| Answer | What woke the box | What to do |
|---|---|---|
| `2` | Infrared | Another remote may use the same code |
| `3` | A timer | Something on the box asked for it |
| `4` | Bluetooth | With the Bluetooth remote and older [kernel fixes](kernel.md), this was the remote's battery level. Update them |
| `8` | HDMI-CEC | The TV selected the box's input, which it may also do when it is turned on. Without the current [kernel fixes](kernel.md) a receiver can wake the box too |

## Reporting a problem

Open [an issue here](https://github.com/tylerfeldstein/moonfin-coreelec/issues), and not with Moonfin or CoreELEC. These help:

- [ ] What `./moonfin check` prints
- [ ] The version, from the last line of `./moonfin install`
- [ ] The part of the log where it went wrong
- [ ] Your TV and receiver, and how the box is connected

> [!WARNING]
> Read the log before you post it. It can contain titles from your library and the address of your server.
