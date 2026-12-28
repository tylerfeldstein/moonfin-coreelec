# Security policy

## Which version gets fixes

The newest one, which is what is on the `main` branch. [Updating](docs/updating.md#this-repository) shows how to get it onto your box.

## Report a problem

Please don't open an issue for a security problem, because everybody could read it before there is a fix. [Report it privately on GitHub](https://github.com/tylerfeldstein/moonfin-coreelec/security/advisories/new) instead. If you have no GitHub account, use the Contact page of [tylerfeldstein.us](https://tylerfeldstein.us).

It helps to know:

- the version, from the last line of `./moonfin install`, and what `./moonfin check` prints
- what somebody could do, and what they need for it, such as being in your network
- the steps that show it

I look after this in my spare time. I'll answer you there, work out the fix with you, and publish it with a security advisory. The advisory names you if you'd like that.

## What belongs here

- Somebody without the password can read or change something on the settings page, or a website that is open in your browser can.
- A film, a subtitle or a live channel makes the player run code or write files.
- `./moonfin` or the build does something to your computer or the box that the guides don't say.
- A password ends up in a log.

Some limits are known. The settings page has no encryption of its own, and whoever has its password can change everything on the box, as with SSH. That is why the box's port should never be open to the internet. [Who can open it](docs/settings-page.md#who-can-open-it) has more about it. A new CoreELEC also has the password `coreelec` until you choose another.

## What belongs elsewhere

| The problem is in | Tell |
|---|---|
| Moonfin on other devices too | [Moonfin](https://github.com/Moonfin-Client/Moonfin-Core) |
| CoreELEC with Kodi too | [CoreELEC](https://github.com/CoreELEC/CoreELEC) |
| Your media server | The people who make it |

If you aren't sure, send it to me and I'll help you find the right place.
