# Picture and sound

Moonfin tells the server what this box can play, and the server then sends the file as it is. Nothing is converted unless it is on the list at the end of this page.

## Video

HEVC, H.264, AV1, MPEG-2 and VC-1 go to the box's decoder, up to 4K at 60 Hz. The TV gets the format that is in the file: SDR, HDR10, HDR10+, HLG or Dolby Vision. HDR10+ is only sent to a TV that says it takes it.

When a film starts, the TV switches to the film's frame rate, such as 23.976 Hz, and back to 60 Hz when it ends. The picture is black for a moment each time. This is normal, and it is what keeps the motion even.

For Dolby Vision, see [Dolby Vision](dolby-vision.md).

## Sound

Dolby TrueHD, Dolby Digital Plus and Dolby Digital, with or without Atmos, and DTS and DTS-HD are passed on untouched, so that your receiver decodes them. Everything else, such as AAC, FLAC and Opus, is decoded on the box and sent as PCM with up to eight channels.

Moonfin reads which formats your TV or receiver accepts and does not send others. If it cannot take TrueHD, for instance, the box decodes the track and sends PCM instead. If the TV gives a wrong list, `MAML_IGNORE_AUD_CAP=1` in `/storage/moonfin/moonfin.env` makes Moonfin send every format untouched.

I tried this with one receiver that accepts all of them. I haven't tried it with a TV on its own or with a soundbar, where the list matters most, so reports are welcome.

## Subtitles

Text subtitles (SRT, WebVTT, ASS) are drawn by Moonfin, with the look you choose in its settings. ASS subtitles lose their own styling. Picture subtitles (PGS from Blu-ray, VobSub from DVD, and DVB) are shown as they are.

## When the server converts

- VP9 video, and any other codec not named above.
- A bitrate limit set in Moonfin that is lower than the file's.
- PGS or ASS subtitles, if you turned off direct play for them in Moonfin's settings.

If Jellyfin converts something else, its dashboard says why while the title is playing.
