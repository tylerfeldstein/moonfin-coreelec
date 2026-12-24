# Troubleshooting

Moonfin writes what it does to the box's log. This follows it from your computer, and Ctrl+C stops it:

```bash
./moonfin log
```

## check or install cannot reach the box

`./moonfin check` signs in with a key and never asks for a password. Try `ssh root@` and the box's address. If that asks for a password, the key is not on the box yet (step 1 of the [README](../README.md)). If it finds nothing, the box may have a new address, or it is asleep.

If you installed CoreELEC again, SSH refuses the box because its identity changed. `ssh-keygen -R` followed by the address makes it forget the old one.

## The build stops

**"This Docker runs on x86_64."** The build needs an ARM64 computer. There is no way around it for now.

**"Could not fetch" or "is not the file the recipe names."** A download failed or came damaged. Start the build again; it keeps what it already has.

**"Patch does not apply."** One of the projects this builds on has changed in a way the patches don't expect. That should only happen if you changed `versions.lock`.

**It ran out of memory.** Give Docker 8 GB in its settings if you can.

To start over completely, remove the container and the folder, and build again:

```bash
docker rm -f moonfin-build
```

```bash
rm -rf build
```

## The TV stays black

1. Look at whether Moonfin runs: `ssh root@192.168.1.50 systemctl status moonfin`.
2. If it starts again and again, look at the log. A line with "error while loading shared libraries" or "symbol lookup error" means that CoreELEC was updated after the build. Build and install again.
3. If the log says "no 2160p60hz", the TV or receiver does not offer 4K at 60 Hz on that input. Many TVs have a setting for each HDMI input, called something like Enhanced, Deep Colour or UHD Colour, and some receivers have one too. Use a cable that is rated for 18 Gbps.
4. `./moonfin remove` gets you back to Kodi in the meantime.

## A film does not start, or has the wrong picture

- **Dolby Vision plays as HDR10:** the box has no Dolby Vision module, or the module did not load. See [Dolby Vision](dolby-vision.md).
- **The picture is black for a second or two when a film starts or ends:** the TV is changing its refresh rate. That is normal.
- **The picture goes black after a jump, in a film with two Dolby Vision layers:** see [the kernel fixes](kernel.md).
- **The server is converting:** look at the server's dashboard during the film. [Picture and sound](picture-and-sound.md) says what the box takes.

## A live channel stops

Look for lines beginning with `live:` in the log. They show that the server went over to another source for the channel, which the player follows by itself. If the log has "HTTP error" or "Connection timed out" instead, the server stopped sending, and its own log says why.

## No sound

Look at the log when the film starts. It names the format Moonfin sends. If that is TrueHD, DTS or another format your TV or receiver can't decode, it is giving Moonfin a wrong list of what it takes. Please open an issue with those lines, and choose another audio track for the time being.

If you have sound with some films but not with others right after you changed a cable or a setting on the receiver, turn the TV and the receiver off and on, so the box reads the list again.

## The remote

- **Nothing happens over Bluetooth:** pair the remote in Kodi. `./moonfin remove` brings Kodi back, and `./moonfin install` returns to Moonfin.
- **It works, but stops after the box slept for hours:** see [the kernel fixes](kernel.md). Until then, unplugging the box brings it back.
- **The volume or power button does nothing on the TV:** HDMI-CEC is off in the TV or receiver, or the box has a wrong address. See [Remote, TV and receiver](remote-and-tv.md).

## Reporting a problem

Open an issue here, and not with Moonfin or CoreELEC. Useful things to add are the output of `./moonfin check`, the version from the last line of `./moonfin install`, and the part of the log where it went wrong. Read the log before you post it: it can contain titles from your library and the address of your server.
