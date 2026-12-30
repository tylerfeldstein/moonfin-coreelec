<div align="center">

# Moonfin on CoreELEC

**A Jellyfin client that starts in place of Kodi, on the TV box you already have.**<br>
4K, Dolby Vision, HDR10+ and lossless sound go to your TV and receiver as they are in the file.

[![Donate with Bitcoin, Lightning, Ethereum, Zcash or Monero](https://img.shields.io/badge/Donate-Bitcoin%20%C2%B7%20Lightning%20%C2%B7%20Ethereum%20%C2%B7%20Zcash%20%C2%B7%20Monero-f7931a?logo=bitcoin&logoColor=white)](https://tylerfeldstein.us/?tip=1)
[![Buy me a coffee](https://img.shields.io/badge/Buy%20me%20a-coffee-ffdd00?logo=buymeacoffee&logoColor=black)](https://buymeacoffee.com/tylerfeldstein)
[![Hire me](https://img.shields.io/badge/hire-me-0a7ea4)](https://tylerfeldstein.us)
[![License: GPL-3.0](https://img.shields.io/badge/license-GPL--3.0-blue)](LICENSE)
[![Moonfin 3.2.0](https://img.shields.io/badge/Moonfin-3.2.0-7b5ea7)](https://github.com/Moonfin-Client/Moonfin-Core)
[![CoreELEC 22](https://img.shields.io/badge/CoreELEC-22-1793d1)](https://coreelec.org)

[Install](#install) · [Settings page](#6-open-the-settings-page) · [Guides](#guides) · [Commands](#every-command) · [Troubleshooting](docs/troubleshooting.md) · [Credits](#credits) · [Donate](#donate)

</div>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/overview-dark.svg">
  <img src="docs/images/overview-light.svg" alt="The media server sends the file to the box as it is. On the box, Moonfin shows the menus, the player reads the file, and the Amlogic decoder makes the picture. HDMI carries both on to the receiver and the TV.">
</picture>

[Moonfin](https://github.com/Moonfin-Client/Moonfin-Core) is a client for Jellyfin and other media servers. This repository builds it for [CoreELEC](https://coreelec.org) and puts it on the box. It draws straight on the screen, without a desktop underneath, and plays through the box's own Amlogic decoder.

> [!NOTE]
> This is an unofficial project. The people behind Moonfin and CoreELEC have nothing to do with it, so please bring problems [here](https://github.com/tylerfeldstein/moonfin-coreelec/issues) and not to them.

## What you get

| | |
|---|---|
| **Picture** | HEVC, H.264, AV1, MPEG-2 and VC-1 up to 4K at 60 Hz, in SDR, HDR10, HDR10+, HLG and [Dolby Vision](docs/dolby-vision.md) |
| **Sound** | TrueHD, Dolby Digital Plus, DTS and DTS-HD, with or without Atmos, sent on untouched |
| **Motion** | The TV changes to the film's own frame rate and back |
| **Remote** | The box's remote over Bluetooth and infrared, or the TV's remote through HDMI-CEC |
| **Power** | One button for the box, the TV and the receiver, to sleep and to wake |
| **Settings page** | CoreELEC's settings and Moonfin's, [on your phone or computer](docs/settings-page.md): Wi-Fi, Bluetooth, backups, services |
| **Live TV** | Channels and guide from your server. The player keeps going when an IPTV server changes the source |
| **The way back** | One command brings Kodi back as you left it |

<div align="center">
  <img src="docs/images/settings-phone.png" width="860" alt="The settings page on a phone: the menu, the settings of Moonfin, the networks, and the Bluetooth devices.">
  <br><sub>The settings page, on a phone. The names are examples.</sub>
</div>

It works in any home network. The box, a TV and your media server are all it needs; there is no extra server to run and no account to make.

## What you need

| | Needed | Good to know |
|---|---|---|
| **Box** | A Ugoos AM9 Pro (Amlogic S905X5) with CoreELEC 22, "Amlogic-no" | The only box this was tried on. Others with the S905X5 may work. Older chips use another CoreELEC image and will not |
| **TV** | 3840x2160 at 60 Hz | Moonfin draws its menus in that mode |
| **Server** | Jellyfin, Emby, Plex or Silo | All testing was done with Jellyfin 12 |
| **Computer** | A Mac with Apple silicon, or an ARM64 Linux machine | A PC with an Intel or AMD processor will not do: the build runs ARM64 programs |
| **Disk space** | 10 GB on the computer, 600 MB on the box | 20 GB on the computer if you also build the [kernel fixes](docs/kernel.md) |

<details>
<summary><b>Get the tools on your computer</b> (Docker, Git, Python 3, rsync)</summary>

**On a Mac**, this installs Git and Python 3. A Mac already has an rsync:

```bash
xcode-select --install
```

For Docker, install [Docker Desktop](https://docs.docker.com/desktop/setup/install/mac-install/) and start it. In its settings, under Resources, give it at least 8 GB of memory.

**On Debian or Ubuntu for ARM64:**

```bash
sudo apt install git python3 rsync docker.io
```

```bash
sudo usermod -aG docker "$USER"
```

Sign out and in again after the second command.

**Check it.** This must answer `aarch64`:

```bash
docker info -f '{{.Architecture}}'
```

</details>

<details>
<summary><b>Why is there no download?</b></summary>

Moonfin has to be built against the exact libraries of your CoreELEC version, and some of what goes into the build belongs to Amlogic and Arm and may not be passed on by others. So your computer does the building. One command starts it, and it takes minutes.

</details>

## Install

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/steps-dark.svg">
  <img src="docs/images/steps-light.svg" alt="Prepare the box, get this repository, build, install, play. The first and last happen at the box, the others on your computer.">
</picture>

Commands are for a terminal on **your computer** unless it says otherwise. Replace `192.168.1.50` with the address of your box everywhere.

You don't need to know Linux. Copy each command, press Enter, and compare what you see with what is shown here. Before step 4 nothing on the box changes, and [one command](#going-back-to-kodi) undoes step 4.

<div align="center">
  <img src="docs/images/install.gif" width="760" alt="A terminal running the three commands: check shows the box, build ends with the finished release, and install ends with the address of the settings page.">
  <br><sub>The three commands that do the work. The five minutes of building are cut out.</sub>
</div>

### 1. Prepare the box

> [!TIP]
> If the box still runs Android, start with [Installing CoreELEC on the AM9 Pro](docs/coreelec-on-the-am9-pro.md) and come back.

> [!IMPORTANT]
> Use a CoreELEC release and not a nightly. A nightly box updates itself almost every day, and after each update Moonfin has to be built again ([why](docs/updating.md#nightlies)). Take `22.0-Piers_rc2` from the [CoreELEC releases](https://github.com/CoreELEC/CoreELEC/releases/tag/22.0-Piers_rc2).

Start the box with Kodi once, and do this there:

- [ ] Connect the network, and pair the remote if it uses Bluetooth. The pairing belongs to CoreELEC, so Moonfin will find it.
- [ ] In the CoreELEC settings, under **Services**, turn on **SSH** and choose a password.
- [ ] Note the IP address, shown in the CoreELEC settings under **Connections**.

The build signs in to the box with a key. If you don't have one yet, make it, and press Enter at each question:

```bash
ssh-keygen -t ed25519
```

Copy it to the box. This asks for the password you chose a moment ago:

```bash
ssh-copy-id root@192.168.1.50
```

Now this has to answer without a password:

```bash
ssh root@192.168.1.50 uptime
```

### 2. Get this repository

```bash
git clone https://github.com/tylerfeldstein/moonfin-coreelec.git
```

```bash
cd moonfin-coreelec
```

```bash
cp box.conf.example box.conf
```

Open `box.conf` in an editor and put in the address of your box:

```ini
BOX=root@192.168.1.50
```

Then let it look at the box and at your computer. This changes nothing:

```bash
./moonfin check
```

You should see something like this:

```text
Docker         ARM64, running
CoreELEC       CoreELEC 22.0-Piers_rc2 (Amlogic-no.aarch64), kernel 5.15.196
Box            s6_s905x5_ugoos_am9_pro
Free space     46119 MB on /storage
4K at 60 Hz    yes
HDMI address   2.1.0.0
Services       moonfin inactive, kodi active
```

If a line says that something is missing, sort that out first. [Troubleshooting](docs/troubleshooting.md#check-or-install-cannot-reach-the-box) covers the usual ones.

### 3. Build

```bash
./moonfin build
```

It copies the libraries of your CoreELEC version from the box, downloads the sources of Moonfin, Flutter and flutter-pi from their own projects, adds the changes in this repository, and compiles everything in a Docker container. The first build took about 5 minutes on my Mac (Apple M3 Max), downloads included. The last line says that it worked:

```text
Moonfin 3.2.0 for CoreELEC 8ab33422 is in build/release (452 files)
```

Everything goes into the folder `build/` and a container named `moonfin-build`. The box is only read from.

### 4. Install

```bash
./moonfin install
```

```text
copying 173M to the box
Moonfin 3.2.0 is running (release b6587bc38387).
The settings page is http://192.168.1.50
```

This stops Kodi and starts Moonfin, which also starts with the box from now on. After a few seconds the TV shows Moonfin's welcome screen.

### 5. Play

1. Choose your server if it is in the list, or **Add Server** and **Server Address**. Type the address as you would in a browser, with `https://` or `http://` and the port. With Jellyfin that is usually `http://` + the server's address + `:8096`.
2. Sign in. Jellyfin's Quick Connect saves you typing a password with the remote.
3. Start a film you know, and look at the TV's own information panel to see which picture format arrived.

HDR10, HDR10+ and HLG need nothing more. Two things may need another step:

| You want | Do this |
|---|---|
| Dolby Vision instead of HDR10 | Add the module that CoreELEC needs for it: [Dolby Vision](docs/dolby-vision.md) |
| Clean jumps in films with two Dolby Vision layers, and waking the box over Bluetooth | Install [the kernel fixes](docs/kernel.md). They are optional |

### 6. Open the settings page

Kodi is off now, and CoreELEC's settings were inside it. They are on a web page instead. Open the box's address on your phone or computer:

```text
http://192.168.1.50
```

The password is the one you chose for SSH in step 1.

<div align="center">
  <img src="docs/images/settings-phone.gif" width="280" alt="Signing in on a phone, changing a setting of Moonfin, and looking at the Bluetooth devices.">
</div>

[The settings page](docs/settings-page.md) explains every section, with steps for the usual things.

## Living with it

What people want to do most often, and where:

| I want to | Do this |
|---|---|
| Change how the box and the TV turn each other on and off | Settings page, [Moonfin](docs/settings-page.md#change-what-happens-with-the-tv) |
| Move the box to Wi-Fi | Settings page, [Connections](docs/settings-page.md#connect-to-wi-fi) |
| Pair a new remote or headphones | Settings page, [Bluetooth](docs/settings-page.md#pair-a-remote-or-headphones) |
| Make a backup before I change something | Settings page, [System](docs/settings-page.md#make-a-backup) |
| Restart a box that acts up | Settings page, Moonfin, **Restart Moonfin** or **Restart the box** |
| Get a newer Moonfin or CoreELEC | [Updating](docs/updating.md) |
| Find out why something doesn't play | [Troubleshooting](docs/troubleshooting.md) |

## Going back to Kodi

```bash
./moonfin remove
```

Kodi starts again with your settings as you left them. If you installed the kernel fixes, take those out as well and restart the box:

```bash
./moonfin kernel remove
```

```bash
ssh root@192.168.1.50 reboot
```

Your Moonfin sign-in stays on the box in case you come back. To delete that too:

```bash
ssh root@192.168.1.50 rm -r /storage/moonfin/data
```

## Every command

| Command | What it does | Changes the box |
|---|---|:---:|
| `./moonfin check` | Looks at the box and at your computer | no |
| `./moonfin build` | Builds for the CoreELEC version on the box | no |
| `./moonfin build FILE.tar` | Builds for the version in a CoreELEC update file | no |
| `./moonfin install` | Installs the last build and starts it | yes |
| `./moonfin remove` | Removes Moonfin and starts Kodi | yes |
| `./moonfin password` | Sets a password for the [settings page](docs/settings-page.md#the-password) alone | yes |
| `./moonfin log` | Follows the log. <kbd>Ctrl</kbd>+<kbd>C</kbd> stops it | no |
| `./moonfin test` | Runs the tests on your computer | no |
| `./moonfin kernel build` | Builds the [kernel fixes](docs/kernel.md) | no |
| `./moonfin kernel install` | Installs them. They start with the next restart | yes |
| `./moonfin kernel remove` | Puts CoreELEC's own kernel back | yes |

## Guides

| Setting up | Using it | Behind it |
|---|---|---|
| [CoreELEC on the AM9 Pro](docs/coreelec-on-the-am9-pro.md)<br>From Android to CoreELEC | [Remote, TV and receiver](docs/remote-and-tv.md)<br>Buttons, sleep and wake, HDMI-CEC | [How it works](docs/how-it-works.md)<br>The parts, and which file does what |
| [Dolby Vision](docs/dolby-vision.md)<br>With and without the module | [The settings page](docs/settings-page.md)<br>Wi-Fi, Bluetooth, backups and more, from your phone | [Changing the code](docs/changing-the-code.md)<br>Tests, patches, a newer Moonfin |
| [The kernel fixes](docs/kernel.md)<br>What they repair, how to undo them | [Picture and sound](docs/picture-and-sound.md)<br>What plays as it is | [Updating](docs/updating.md)<br>A new CoreELEC or a new version |
| | [Settings by command](docs/settings.md)<br>Every variable, and where files are | [Troubleshooting](docs/troubleshooting.md)<br>Black screen, no sound, a build that stops |

## What is missing

- Trailers and the moving previews on the home screen are off. The box can decode one 4K video at a time, and that one is kept for the film.
- VP9 video is converted by the server, because the player does not send it to the decoder yet.
- Styled ASS subtitles are shown as plain text, without their fonts and positions.
- The volume buttons control the TV or receiver over HDMI-CEC. Moonfin has no volume of its own here.
- Downloads for watching offline are untested.

## Contributing

Problems, reports from other boxes, and code are all welcome. [Contributing](CONTRIBUTING.md) shows how, and everybody who takes part follows the [Code of Conduct](CODE_OF_CONDUCT.md). [Accessibility](ACCESSIBILITY.md) says what there is for people who see, hear or press buttons differently. If you've found a security problem, please [report it privately](SECURITY.md) and not in an issue.

## Credits

Most of what you see and hear is the work of other people. This repository is the part in between.

| Project | What it does here |
|---|---|
| [Moonfin](https://github.com/Moonfin-Client/Moonfin-Core) | The app itself: every screen and every button |
| [CoreELEC](https://github.com/CoreELEC/CoreELEC) | The system on the box, with the kernel and the drivers for Amlogic chips. The settings page runs [its settings program](https://github.com/CoreELEC/service.coreelec.settings) |
| [flutter-pi](https://github.com/ardera/flutter-pi) and [flutter-ci](https://github.com/ardera/flutter-ci) | Run a Flutter app without a desktop, and build the engine for it |
| [Kodi](https://github.com/xbmc/xbmc) | Parts of the player were adapted from its Amlogic player |
| [FFmpeg](https://ffmpeg.org) | Reads the files, and decodes the sound that isn't passed on |
| [Flutter](https://github.com/flutter/flutter) | What Moonfin is written with |
| [libcec](https://github.com/Pulse-Eight/libcec) | Talks to the TV and receiver. It comes with Moonfin, changed to [follow the HDMI-CEC specification](shell/libcec/patches) |
| [BlueZ](https://github.com/bluez/bluez) | Bluetooth, and the program one of the kernel fixes changes |
| [Jellyfin](https://github.com/jellyfin/jellyfin) | The server all of this was tested with |

scm2ejm wrote one of the [kernel fixes](docs/kernel.md). [dangerouslaser](https://github.com/dangerouslaser/ugoos-am9-pro-coreelec-emmc) wrote the script that puts CoreELEC on the AM9 Pro's internal storage.

## Donate

> [!IMPORTANT]
> **Please give to the projects above first.** Without them there would be nothing here to install. If you have one coffee to give, give it to them, and star their repositories while you are there.

| Give to them first | How |
|---|---|
| **Moonfin** | [Buy them a coffee](https://www.buymeacoffee.com/moonfin) |
| **flutter-pi** | [Sponsor ardera on GitHub](https://github.com/sponsors/ardera) |
| **Kodi** | [Donate to Team Kodi](https://kodi.tv/contribute/donate) |
| **FFmpeg** | [Donate to FFmpeg](https://ffmpeg.org/donations.html) |
| **Jellyfin** | [Contribute](https://jellyfin.org/contribute/), with code, translations or money |
| **CoreELEC** | They don't take donations: "We are doing this for fun not for profit." Help on [their forum](https://discourse.coreelec.org), or test a release and report what you find |

Still have some change left? Then this is my part. It's free, and it stays that way. My bank account is open source too: anyone can look, and there's not much to see. If this earned a place on your TV, toss a few sats my way. It keeps me fed, and it keeps me tinkering until someone hires me.

Better yet, hire me. My TV box has steady work; I'd like some too. I taught a TV box to run an app that was never made for it, down to the kernel, for fun, so imagine what I'd do for a salary: [tylerfeldstein.us](https://tylerfeldstein.us).

<table>
  <tbody>
  <tr>
    <td align="center" width="33%">
      <a href="https://tylerfeldstein.us/?tip=bitcoin"><picture>
        <source media="(prefers-reduced-motion: reduce)" srcset="https://raw.githubusercontent.com/tylerfeldstein/tylerfeldstein/main/images/donate/bitcoin.png">
        <img src="https://raw.githubusercontent.com/tylerfeldstein/tylerfeldstein/main/images/donate/bitcoin.webp" width="130" alt="A gold Bitcoin that turns">
      </picture></a><br>
      <a href="https://tylerfeldstein.us/?tip=bitcoin"><img src="https://raw.githubusercontent.com/tylerfeldstein/tylerfeldstein/main/images/donate/bitcoin-button.png" width="130" alt="Donate Bitcoin"></a><br>
      <sub>On-chain</sub>
    </td>
    <td align="center" width="33%">
      <a href="https://tylerfeldstein.us/?tip=lightning"><picture>
        <source media="(prefers-reduced-motion: reduce)" srcset="https://raw.githubusercontent.com/tylerfeldstein/tylerfeldstein/main/images/donate/lightning.png">
        <img src="https://raw.githubusercontent.com/tylerfeldstein/tylerfeldstein/main/images/donate/lightning.webp" width="130" alt="A violet and gold Lightning coin that turns">
      </picture></a><br>
      <a href="https://tylerfeldstein.us/?tip=lightning"><img src="https://raw.githubusercontent.com/tylerfeldstein/tylerfeldstein/main/images/donate/lightning-button.png" width="130" alt="Donate Lightning"></a><br>
      <sub>Instant</sub>
    </td>
    <td align="center" width="33%">
      <a href="https://tylerfeldstein.us/?tip=ethereum"><picture>
        <source media="(prefers-reduced-motion: reduce)" srcset="https://raw.githubusercontent.com/tylerfeldstein/tylerfeldstein/main/images/donate/ethereum.png">
        <img src="https://raw.githubusercontent.com/tylerfeldstein/tylerfeldstein/main/images/donate/ethereum.webp" width="130" alt="A blue and silver Ethereum coin that turns">
      </picture></a><br>
      <a href="https://tylerfeldstein.us/?tip=ethereum"><img src="https://raw.githubusercontent.com/tylerfeldstein/tylerfeldstein/main/images/donate/ethereum-button.png" width="130" alt="Donate Ethereum"></a><br>
      <sub>On-chain</sub>
    </td>
  </tr>
  </tbody>
  <tbody>
  <tr>
    <td align="center" width="33%">
      <a href="https://tylerfeldstein.us/?tip=zcash"><picture>
        <source media="(prefers-reduced-motion: reduce)" srcset="https://raw.githubusercontent.com/tylerfeldstein/tylerfeldstein/main/images/donate/zcash.png">
        <img src="https://raw.githubusercontent.com/tylerfeldstein/tylerfeldstein/main/images/donate/zcash.webp" width="130" alt="A black and gold Zcash coin that turns">
      </picture></a><br>
      <a href="https://tylerfeldstein.us/?tip=zcash"><img src="https://raw.githubusercontent.com/tylerfeldstein/tylerfeldstein/main/images/donate/zcash-button.png" width="130" alt="Donate Zcash"></a><br>
      <sub>Shielded</sub>
    </td>
    <td align="center" width="33%">
      <a href="https://tylerfeldstein.us/?tip=monero"><picture>
        <source media="(prefers-reduced-motion: reduce)" srcset="https://raw.githubusercontent.com/tylerfeldstein/tylerfeldstein/main/images/donate/monero.png">
        <img src="https://raw.githubusercontent.com/tylerfeldstein/tylerfeldstein/main/images/donate/monero.webp" width="130" alt="A copper and silver Monero coin that turns">
      </picture></a><br>
      <a href="https://tylerfeldstein.us/?tip=monero"><img src="https://raw.githubusercontent.com/tylerfeldstein/tylerfeldstein/main/images/donate/monero-button.png" width="130" alt="Donate Monero"></a><br>
      <sub>Private</sub>
    </td>
    <td align="center" width="33%">
      <a href="https://buymeacoffee.com/tylerfeldstein"><picture>
        <source media="(prefers-reduced-motion: reduce)" srcset="https://raw.githubusercontent.com/tylerfeldstein/tylerfeldstein/main/images/donate/latte.png">
        <img src="https://raw.githubusercontent.com/tylerfeldstein/tylerfeldstein/main/images/donate/latte.webp" width="130" alt="A latte in a double-walled glass that turns">
      </picture></a><br>
      <a href="https://buymeacoffee.com/tylerfeldstein"><img src="https://cdn.buymeacoffee.com/buttons/v2/default-yellow.png" width="130" alt="Buy me a coffee"></a><br>
      <sub>Card</sub>
    </td>
  </tr>
  <tr>
    <td align="center" colspan="3">Pick a coin to get its payment details and QR code.</td>
  </tr>
  </tbody>
</table>

## License

This repository is under the [GPL, version 3](LICENSE), as Moonfin is. The player in `player/` has parts that were adapted from Kodi, and `web/` works with CoreELEC's settings program. `shell/` works with flutter-pi, which has the MIT license. [NOTICE](NOTICE) lists what comes from where.

Dolby Vision, Dolby Atmos and Dolby TrueHD are trademarks of Dolby Laboratories. This repository contains nothing made by Dolby.
