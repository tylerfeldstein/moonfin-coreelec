# Picture and sound

[Back to the start](../README.md) · See also: [Dolby Vision](dolby-vision.md), [Settings](settings.md)

Moonfin tells the server what this box can play, and the server then sends the file as it is. This is how each part of a file travels:

```mermaid
flowchart LR
    F["The file"] --> V{"Video codec"}
    F --> A{"Sound"}
    F --> S{"Subtitles"}
    V -- "HEVC, H.264, AV1,<br>MPEG-2, VC-1" --> VD["The box's decoder"]
    V -- "VP9 and others" --> SV["The server converts"] --> VD
    A -- "Dolby and DTS that<br>your receiver takes" --> AP["Passed on untouched"]
    A -- "everything else" --> AD["Decoded on the box,<br>sent as PCM"]
    S -- "SRT, WebVTT, ASS" --> ST["Drawn by Moonfin"]
    S -- "PGS, VobSub, DVB" --> SP["Shown as they are"]
```

## Video

| | Plays as it is |
|---|---|
| **Codecs** | HEVC, H.264, AV1, MPEG-2, VC-1 |
| **Size** | Up to 3840x2160 at 60 Hz |
| **Picture formats** | SDR, HDR10, HDR10+, HLG, and [Dolby Vision](dolby-vision.md) with the module |

HDR10+ is only sent to a TV that says it takes it.

When a film starts, the TV switches to the film's frame rate, such as 23.976 Hz, and back to 60 Hz when it ends. The picture is black for a moment each time. This is normal, and it is what keeps the motion even. Between two titles in SDR that play one after the other at the same or nearly the same rate, such as trailers before a film, the TV stays in its mode and the next one starts at once.

## Sound

| In the file | What your receiver gets |
|---|---|
| Dolby TrueHD, with or without Atmos | Untouched |
| Dolby Digital Plus and Dolby Digital, with or without Atmos | Untouched |
| DTS and DTS-HD | Untouched |
| AAC, FLAC, Opus and everything else | PCM with up to eight channels, decoded on the box |
| Any of these that the receiver doesn't take | PCM, decoded on the box |

Moonfin reads from the TV or receiver which formats it accepts, and does not send others.

<details>
<summary><b>The TV or receiver gives a wrong list</b></summary>

This makes Moonfin send every format untouched, whatever the list says:

```bash
ssh root@192.168.1.50 "echo 'MAML_IGNORE_AUD_CAP=1' >> /storage/moonfin/moonfin.env && systemctl restart moonfin"
```

If you then hear nothing or noise, the list was right. [Settings](settings.md#change-a-setting) says how to take a setting out again.

</details>

> [!NOTE]
> I tried this with one receiver that accepts all of them. I haven't tried it with a TV on its own or with a soundbar, where the list matters most, so reports are welcome.

## Subtitles

| Kind | Formats | How they look |
|---|---|---|
| Text | SRT, WebVTT, ASS | As you choose in Moonfin's settings. ASS loses its own styling |
| Pictures | PGS (Blu-ray), VobSub (DVD), DVB | As they are |

## Live TV

An IPTV server can change to another source for a channel while you watch. The new source has its own clock, and sometimes other tracks or another picture size. The player joins the two:

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/live-dark.svg">
  <img src="images/live-light.svg" alt="Source A's clock says 0:01:15 when the server changes to source B, whose clock says 4:17:20. The player goes on with 0:01:16.">
</picture>

| The new source has | What you notice |
|---|---|
| Another clock, or sound that was missing before | Nothing, or the sound starts |
| Other track numbers | A pause of about an eighth of a second |
| Another video codec | About a second |
| Another picture size and frame rate | About 3 seconds, while the TV changes its mode |

These are from test streams I put together, played on the box.

## When the server converts

- VP9 video, and any other codec not named above.
- A bitrate limit set in Moonfin that is lower than the file's.
- PGS or ASS subtitles, if you turned off direct play for them in Moonfin's settings.

If Jellyfin converts something else, its dashboard says why while the title is playing.
