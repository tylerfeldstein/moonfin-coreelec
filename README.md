# Moonfin on CoreELEC

[Moonfin](https://github.com/Moonfin-Client/Moonfin-Core) is a client for Jellyfin and other media servers. This repository builds it for [CoreELEC](https://coreelec.org) and puts it on a TV box, where it starts in place of Kodi. It draws straight on the screen, plays through the box's own Amlogic decoder, and sends Dolby Vision, HDR10+ and Dolby Atmos or DTS-HD sound on to the TV and receiver untouched.

It was made for the Ugoos AM9 Pro (Amlogic S905X5), and that is the only box it has been tried on.

This is an unofficial project. The people behind Moonfin and CoreELEC have nothing to do with it, so please bring problems here and not to them.

## What you need

- A box that runs CoreELEC 22 from the "Amlogic-no" images. Other boxes with the S905X5 may work, but nobody has tried one. Older chips use a different CoreELEC image and will not work.
- A TV that takes 3840x2160 at 60 Hz. Moonfin draws its menus in that mode. Films switch the TV to their own frame rate.
- A media server. All testing was done with Jellyfin 12. Moonfin itself also supports Emby, Plex and Silo.
- A computer to build on: a Mac with Apple silicon, or an ARM64 Linux machine. It needs Docker, Git, Python 3 and rsync, and about 10 GB of free disk space, or 20 GB if you also build the [kernel fixes](docs/kernel.md). A PC with an Intel or AMD processor will not do, because the build runs ARM64 programs.

There is no ready-made download. Moonfin has to be built against the exact libraries of your CoreELEC version, and some of what goes into the build may not be passed on by others. Your computer does the building, and one command starts it.

## 1. Prepare the box

If the box still runs Android, read [Installing CoreELEC on the AM9 Pro](docs/coreelec-on-the-am9-pro.md) first.

Use a CoreELEC release and not a nightly. A nightly box updates itself almost every day, and after each update Moonfin has to be built again ([why](docs/updating.md)). Take `22.0-Piers_rc2` from the [CoreELEC releases page](https://github.com/CoreELEC/CoreELEC/releases). My own box runs the nightly of 24 December 2026, so that is the version I have used daily. For `22.0-Piers_rc2` I have checked that everything builds, and an earlier build of Moonfin ran on it.

Start the box once with Kodi, and do these things there:

1. Connect the network, and pair the remote if it uses Bluetooth. The pairing belongs to CoreELEC, so Moonfin will find it.
2. In the CoreELEC settings, under Services, turn on SSH.
3. Note the IP address, shown in the CoreELEC settings under Connections.

The build reads from the box over SSH and signs in with a key. If you don't have a key yet, make one with `ssh-keygen`. Then copy it to the box, with your own address in place of this one:

```bash
ssh-copy-id root@192.168.1.50
```

CoreELEC asks for the password you set when you turned SSH on. After that, `ssh root@192.168.1.50` should work without a password.

## 2. Get this repository

```bash
git clone https://github.com/tylerfeldstein/moonfin-coreelec.git
```

```bash
cd moonfin-coreelec
```

```bash
cp box.conf.example box.conf
```

Open `box.conf` in an editor and put in the address of your box. If your key has a name of its own, add it there too.

Now let it look at the box and at your computer:

```bash
./moonfin check
```

It changes nothing. You should see something like this:

```text
Docker         ARM64, running
CoreELEC       CoreELEC 22.0-Piers_rc2 (Amlogic-no.aarch64), kernel 5.15.196
Box            s6_s905x5_ugoos_am9_pro
Free space     46119 MB on /storage
4K at 60 Hz    yes
HDMI address   2.1.0.0
Services       moonfin inactive, kodi active
```

If a line says something is missing, sort that out before you go on. [Troubleshooting](docs/troubleshooting.md) covers the usual ones.

## 3. Build Moonfin

```bash
./moonfin build
```

The build copies the libraries of your CoreELEC version from the box, and downloads the sources of Moonfin, Flutter and flutter-pi from their own projects. It then adds the changes in this repository and compiles everything in a Docker container. On my Mac (Apple M3 Max) the first build took about 5 minutes, downloads included. An older Mac or a slow connection needs longer.

Everything it makes goes into the folder `build/`, and into a container named `moonfin-build`. The box is only read from.

## 4. Install it

```bash
./moonfin install
```

This copies Moonfin to the box, stops Kodi and starts Moonfin. The TV shows Moonfin's welcome screen after a few seconds, and from now on the box starts with it.

Add your server and sign in with the remote. There is a keyboard on the screen, and Jellyfin's Quick Connect saves you typing a password.

## 5. Play something

Start with a film you know, and check the TV's own information panel to see which picture format it received. HDR10, HDR10+ and HLG need nothing more. Two things may need another step:

- Dolby Vision titles play as HDR10 until the box has a Dolby Vision module, which I can't include here. [Dolby Vision](docs/dolby-vision.md) explains why and what to do.
- Dolby Vision discs with two video layers (profile 7) can go black after you jump to another place, and the box can crash when the TV goes off and on. The fixes for that are in the kernel, and are an extra step that you can take or leave: [The kernel fixes](docs/kernel.md).

## Going back to Kodi

```bash
./moonfin remove
```

Kodi starts again and your Kodi settings are as you left them. Your Moonfin sign-in stays on the box in `/storage/moonfin/data` in case you come back. Delete that folder if you don't want it.

If you installed the kernel fixes, `./moonfin kernel remove` takes those out as well.

## More

| Page | What it is for |
|---|---|
| [Installing CoreELEC on the AM9 Pro](docs/coreelec-on-the-am9-pro.md) | Getting from Android to CoreELEC |
| [Remote, TV and receiver](docs/remote-and-tv.md) | What each button does, sleep and wake, HDMI-CEC |
| [Picture and sound](docs/picture-and-sound.md) | Which formats play directly, and what is converted |
| [Dolby Vision](docs/dolby-vision.md) | What works without the module, and where it goes |
| [The kernel fixes](docs/kernel.md) | What they repair, how to install them and how to undo them |
| [Updating](docs/updating.md) | A new CoreELEC, or a new version of this repository |
| [Troubleshooting](docs/troubleshooting.md) | A black screen, no sound, a build that stops |
| [Settings](docs/settings.md) | The variables you can set, and where the files are |
| [How it works](docs/how-it-works.md) | The parts, and which file does what |
| [Changing the code](docs/changing-the-code.md) | Tests, patches, and moving to a newer Moonfin |

## What is missing

- Trailers and the moving previews on the home screen are off. The box can decode one 4K video at a time, and that one is kept for the film.
- VP9 video is converted by the server, because the player does not send it to the decoder yet.
- Styled ASS subtitles are shown as plain text, without their fonts and positions.
- The volume buttons control the TV or receiver over HDMI-CEC. Moonfin has no volume of its own here.
- Downloads for watching offline are untested.

## Licenses

This repository is under the [GPL, version 3](LICENSE), as Moonfin is. The player in `player/` has parts that were adapted from Kodi, and `shell/` works with flutter-pi, which has the MIT license. [NOTICE](NOTICE) lists what comes from where.
