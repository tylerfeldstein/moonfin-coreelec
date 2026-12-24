# Updating

## CoreELEC

Moonfin is linked to CoreELEC's own libraries, such as FFmpeg and libcec. A CoreELEC update can replace them with versions the old build does not fit, and Moonfin then does not start. So a CoreELEC update and a new Moonfin build belong together:

1. If you installed the kernel fixes, take them out first with `./moonfin kernel remove`.
2. Update CoreELEC. Kodi isn't running to do it, so copy the update file from the [releases page](https://github.com/CoreELEC/CoreELEC/releases) to the box's `/storage/.update` folder and restart the box. For the AM9 Pro that is the `Amlogic-no` file that ends in `.tar`.
3. Build and install Moonfin again:

   ```bash
   ./moonfin build
   ```

   ```bash
   ./moonfin install
   ```

4. Build and install the kernel fixes again if you want them, after a look at [whether CoreELEC has them by now](kernel.md).

The second build is quicker than the first, because Flutter and most of the downloads are already there.

To keep the TV usable, build before you update. The build also works from the update file, without the box:

```bash
./moonfin build CoreELEC-Amlogic-no.aarch64-22.0-Piers_rc2.tar
```

`./moonfin install` compares versions and refuses a build made for another CoreELEC, so you can't mix them up.

### Nightlies

A nightly CoreELEC looks for a newer one almost every day and installs it at the next restart. I found no setting on the box that stops it. One morning Moonfin may simply not start, and it has to be built again. That is why this guide recommends a release.

## This repository

```bash
git pull
```

Then build and install again. Your settings and your sign-in stay.

The install keeps the version before it on the box. To go back to that one, sign in to the box and look at what is there, newest first:

```bash
ls -t /storage/moonfin/releases
```

Point `current` at the second one and restart Moonfin, with the name you found in place of `0123456789ab`:

```bash
ln -sfn releases/0123456789ab /storage/moonfin/current && systemctl restart moonfin
```

This only helps while CoreELEC is still the version that release was built for.
