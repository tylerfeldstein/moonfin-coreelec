# How it works

[Back to the start](../README.md) · See also: [Changing the code](changing-the-code.md), [Picture and sound](picture-and-sound.md)

Moonfin is written with Flutter, and on Linux it expects a desktop: a window system, a media player library, and services for files and passwords. CoreELEC has none of these. This repository puts something in the place of each.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/architecture-dark.svg">
  <img src="images/architecture-light.svg" alt="Moonfin shows its menus through flutter-pi and plays through libmoonfin_aml. Both use the display, decoder and sound drivers in CoreELEC's kernel, which feed HDMI.">
</picture>

## The parts

**[flutter-pi](https://github.com/ardera/flutter-pi)** runs a Flutter app without a window system. It draws with the graphics chip and hands the picture to the display driver. The patches in [shell/patches](../shell/patches) let it draw at 1920x1080 on a 3840x2160 screen, keep the layer see-through so that the film shows below the controls, and cope with a TV that goes away and comes back.

**The plugins** in [shell/plugin](../shell/plugin) are compiled into flutter-pi. One handles the remote's keys, one talks HDMI-CEC through libcec, and one connects Moonfin to the player.

**The player** in [player](../player) is a library of its own, with a small command line program, `amlplay`, for testing. It reads the file with CoreELEC's FFmpeg, gives the compressed video to the box's decoder, and sends sound to the HDMI output. It also sets the TV's refresh rate and picture format, and keeps picture and sound together. A few parts were adapted from Kodi's Amlogic player, and the files say which.

Live television needs one more thing from it. An IPTV server can go over to another source for the same channel without closing the connection. The time stamps then jump, and the sound may appear, disappear or change its format. The player lets the time run on across such a jump, and opens the decoder or the sound output again when the new source needs it. The log has a line beginning with `live:` for each of these.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/live-dark.svg">
  <img src="images/live-light.svg" alt="Source A's clock says 0:01:15 when the server changes to source B, whose clock says 4:17:20. The player goes on with 0:01:16.">
</picture>

**The patches for Moonfin** in [app/patches](../app/patches) tell it that it runs on a CoreELEC box. They connect its player screen to the library, describe to the server what the box can play, and turn off what can't work here. Each patch begins with what it does and why.

**The start-up files** are in [install](../install). `moonfin.service` starts `moonfin-run`, which waits for the TV to offer its 4K mode and then starts flutter-pi. `moonfin-hdmi-watch` runs beside it and helps when the TV or receiver does not lock on to the signal.

**The settings page** is in [web](../web). CoreELEC's settings are an add-on for Kodi. It is ordinary Python that asks Kodi only to draw a window and a few dialogs, so the page runs the add-on that is already on your box, unchanged:

| File | What it does |
|---|---|
| `kodi.py` | Takes Kodi's place. The add-on thinks it opens a window; this keeps the window's contents and hands them to the browser |
| `moonfin.py` | Adds the section Moonfin, in the form the add-on uses for its own |
| `server.py` | The sign-in and the web server. It also leaves out what only makes sense in Kodi, such as updates by themselves |
| `index.html` | The page. It loads nothing from the internet |

`moonfin-web.socket` holds port 80, and systemd starts the program when somebody opens the page. It ends after ten minutes without one. It also runs once at each start of the box, because the add-on is what sets the processor speed and the disk timers, and without Kodi nobody else would start it.

## The build

```mermaid
flowchart LR
    subgraph box["Your box"]
        L["CoreELEC's libraries"]
    end
    subgraph web["Downloaded, at fixed versions"]
        M["Moonfin"]
        P["flutter-pi"]
        FL["Flutter and its engine"]
    end
    subgraph repo["This repository"]
        AP["app/patches"]
        SP["shell/"]
        PL["player/"]
    end
    subgraph docker["Container moonfin-build"]
        C["Compile and test"]
    end
    box --> docker
    web --> docker
    repo --> docker
    docker --> R["build/release"] -- "./moonfin install" --> T["/storage/moonfin<br>on the box"]
```

`./moonfin build` runs these in turn:

| Step | What it does |
|---|---|
| [toolchain/setup-container.sh](../toolchain/setup-container.sh) | Makes the Debian container `moonfin-build`, the first time |
| [toolchain/flutter/fetch.sh](../toolchain/flutter/fetch.sh) | Downloads Flutter, and the engine that ardera/flutter-ci builds for flutter-pi |
| [toolchain/capture-sysroot.sh](../toolchain/capture-sysroot.sh) | Copies the libraries from the box, or takes them from an update file |
| [toolchain/fetch-headers.sh](../toolchain/fetch-headers.sh) | Adds the matching headers. CoreELEC's own recipes, at the commit your version was built from, say which |
| [shell/build.sh](../shell/build.sh) | Builds flutter-pi with the patches and plugins |
| [player](../player/CMakeLists.txt) | Builds the player and its tests |
| [app/build.sh](../app/build.sh) | Fetches Moonfin, applies the patches, runs their tests, and builds the app |
| [install/assemble.py](../install/assemble.py) | Puts it all in `build/release`, with a list of checksums |

The versions of everything that is downloaded are fixed in [versions.lock](../versions.lock). Only what belongs to CoreELEC follows your box.

## Why there is no download

The finished program is linked to the libraries of one CoreELEC version, so a separate download would be needed for each, and for every nightly. The build also uses files that belong to Amlogic and Arm. CoreELEC may give them to you, but I can't pass them on.

## The sleep and wake cycle

What you see of it is in [Remote, TV and receiver](remote-and-tv.md#sleep-and-wake). This is what happens inside.

The box's power button reaches the HDMI-CEC plugin. It asks the player to stop, so that the server gets your place in the film, turns the TV off, and puts the box to sleep. On waking it opens HDMI-CEC again and asks the kernel what woke the box. Only if that was the remote or the box's own button, it turns the TV on and takes the input. libcec is the version of CoreELEC with [two changes](../shell/libcec/patches): it speaks plain HDMI-CEC to every TV, and answers a TV that woke the box by choosing its input. It comes with Moonfin. If the TV is off when the box starts, flutter-pi runs without a screen until there is one.
