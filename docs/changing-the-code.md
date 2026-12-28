# Changing the code

[Back to the start](../README.md) · See also: [How it works](how-it-works.md)

## Tests

```bash
./moonfin test
```

This runs the tests of the plugins, the input script, the Dart packages and the player on your computer. It needs a finished `./moonfin build`, but no box. The tests of the patches for Moonfin run in every build.

> [!NOTE]
> The box's hardware is replaced by stand-ins in these tests. How a film really looks and sounds has to be tried on the box.

## Changing the player, the plugins or the start-up files

| To change | Work in |
|---|---|
| How films are read, decoded, shown and heard | `player/` |
| The remote, HDMI-CEC, the drawing | `shell/plugin/`, `shell/patches/`, `shell/keymap/` |
| How Moonfin is started and installed | `install/` |
| The settings page | `web/` |
| The diagrams in this guide | `docs/images/draw.py` |

Then build and install again. A build repeats every step, but the ones with no changes are short.

```bash
./moonfin build && ./moonfin install
```

### Try the player without Moonfin

`amlplay` is the player as a command. Take it and its library out of the container:

```bash
docker cp moonfin-build:/build/player/amlplay build/ && docker cp -L moonfin-build:/build/player/libmoonfin_aml.so build/
```

Copy both to the box with a film of your own, here `film.mkv`:

```bash
ssh root@192.168.1.50 mkdir -p /tmp/play && scp build/amlplay build/libmoonfin_aml.so film.mkv root@192.168.1.50:/tmp/play/
```

`/tmp` is in the box's memory, so take a short clip. Stop Moonfin and play it:

```bash
ssh -t root@192.168.1.50 'systemctl stop moonfin; cd /tmp/play && LD_LIBRARY_PATH=. ./amlplay film.mkv'
```

Clean up and start Moonfin again:

```bash
ssh root@192.168.1.50 'rm -r /tmp/play; systemctl start moonfin'
```

Without a file, `amlplay` lists its options.

## Changing a patch for Moonfin

`build/app-src` is Moonfin with the patches applied, one commit for each. It is made anew by every build, so work in a copy:

```bash
git clone build/app-src ../moonfin-work
```

Make your change there and commit it, or fold it into the patch it belongs to with `git commit --fixup` and `git rebase --autosquash`. Then write the patches out again. The commit to start from is the one `versions.lock` names for `moonfin-core`:

```bash
rm app/patches/*.patch
```

```bash
git -C ../moonfin-work format-patch --zero-commit --no-signature -o "$PWD/app/patches" d0eb05edd1cef0602fbb4483dc924f878547f00c
```

## Moving to a newer Moonfin

1. Fetch the new version's tag into your copy, and put the patches on top of it with `git rebase --onto`.
2. Sort out the conflicts. Every place the patches touch has a comment that says why CoreELEC differs.
3. Look for new code that needs the same treatment: anything that starts only on a desktop, a new way to show video, or a new caller of the mpv player. `PlatformDetection.isCoreElec` marks the existing places.
4. Write the patches out, put the new tag and commit in `versions.lock`, and build. If Moonfin moved to another Flutter version, `versions.lock` and `toolchain/flutter/fetch.sh` need the new one too, with an engine from [ardera/flutter-ci](https://github.com/ardera/flutter-ci/releases).

## Sending a change

Pull requests are welcome, and [Contributing](../CONTRIBUTING.md) goes through one from start to finish. Say which box, CoreELEC version, TV and receiver you tried it with. Please leave out anything that belongs to Dolby, Amlogic or Arm, and don't link to it.

Changes that are useful to every Moonfin user belong in [Moonfin](https://github.com/Moonfin-Client/Moonfin-Core), and driver fixes at [CoreELEC](https://github.com/CoreELEC).
