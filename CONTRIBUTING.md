# Contributing

Thank you for wanting to help. This was made on one box, one TV and one receiver, so a report from other devices is worth as much as code.

Everybody who takes part here follows the [Code of Conduct](CODE_OF_CONDUCT.md).

## Report a problem

[Troubleshooting](docs/troubleshooting.md) is sorted by what you see. If it doesn't help, [open an issue here](https://github.com/tylerfeldstein/moonfin-coreelec/issues/new/choose), and not with Moonfin or CoreELEC, who have nothing to do with this build. The form asks for what `./moonfin check` prints and for the log.

> [!WARNING]
> Read the log before you post it. It can contain titles from your library and the address of your server.

A security problem doesn't belong in an issue, where everybody can read it. [The security policy](SECURITY.md) says where to send it.

## Change the code

1. For anything larger than a small fix, open an issue first, so that we agree on it before you spend an evening on it.
2. Fork the repository and make a branch. [How it works](docs/how-it-works.md) explains the parts, and [Changing the code](docs/changing-the-code.md) says which folder to work in and how to change a patch.
3. Run the tests. They need a finished build and no box:

   ```bash
   ./moonfin test
   ```

4. Try the change on a box if you have one. The tests replace its hardware with stand-ins, so they can't tell how a film looks and sounds.
5. Change the guides along with the code if they describe what you changed.
6. Open a pull request with one change in it. Say which box, CoreELEC version, TV and receiver you tried it with, or that you couldn't try it on a box.

## Where a change belongs

| It is about | Send it to |
|---|---|
| Moonfin on every device, such as a screen or a server | [Moonfin](https://github.com/Moonfin-Client/Moonfin-Core) |
| The system or the drivers of the box | [CoreELEC](https://github.com/CoreELEC) |
| Running Moonfin on CoreELEC, the player, the settings page, the guides | Here |

## What I can't take

- Anything that belongs to Dolby, Amlogic or Arm, or a link to it. That includes `dovi.ko`, libMali and libamcodec.
- Addresses, passwords, keys or titles from your library. The guides use `192.168.1.50` for the box.

## License

By sending a pull request you agree that your change has the license of the part it is in. [NOTICE](NOTICE) lists them. If you took something from another project, say which one, so that its authors can be named.
