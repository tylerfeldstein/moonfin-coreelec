#!/usr/bin/env python3
"""Draws the diagrams of the guide, each for GitHub's light and dark theme.

    python3 docs/images/draw.py
"""
import pathlib
from html import escape

HERE = pathlib.Path(__file__).parent
FONT = "-apple-system,BlinkMacSystemFont,'Segoe UI',Helvetica,Arial,sans-serif"
MONO = "ui-monospace,SFMono-Regular,Menlo,Consolas,monospace"
THEMES = {
    "light": dict(bg="#ffffff", card="#f6f8fa", line="#d0d7de", ink="#1f2328", soft="#59636e", arrow="#6e7781",
                  blue="#0969da", blue_bg="#ddf4ff", purple="#8250df", purple_bg="#fbefff", green="#1a7f37",
                  green_bg="#dafbe1", amber="#9a6700", amber_bg="#fff8c5", red="#cf222e", red_bg="#ffebe9"),
    "dark": dict(bg="#0d1117", card="#161b22", line="#30363d", ink="#e6edf3", soft="#9198a1", arrow="#7d8590",
                 blue="#58a6ff", blue_bg="#0c2d6b", purple="#bc8cff", purple_bg="#3c1e70", green="#3fb950",
                 green_bg="#0f3d1c", amber="#d29922", amber_bg="#4b2900", red="#f85149", red_bg="#5d0f12"),
}


class Svg:
    def __init__(self, w, h, title, theme):
        self.w, self.h, self.title, self.t, self.out = w, h, title, THEMES[theme], []

    def text(self, x, y, s, size=15, color="ink", weight=400, anchor="middle", mono=False):
        self.out.append(f'<text x="{x}" y="{y}" font-size="{size}" fill="{self.t[color]}" font-weight="{weight}" '
                        f'text-anchor="{anchor}"{f""" font-family="{MONO}" """ if mono else ""}>{escape(s)}</text>')

    def lines(self, x, y, rows, size=14, color="soft", step=None, **kw):
        for i, row in enumerate(rows):
            self.text(x, y + i * (step or size * 1.45), row, size, color, **kw)

    def box(self, x, y, w, h, fill="card", stroke="line", r=12, dash=False, width=1.5):
        self.out.append(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{r}" fill="{self.t[fill]}" '
                        f'stroke="{self.t[stroke]}" stroke-width="{width}"{" stroke-dasharray=\"6 5\"" if dash else ""}/>')

    def card(self, x, y, w, h, title, rows=(), color=None, size=17, mono=False):
        self.box(x, y, w, h, f"{color}_bg" if color else "card", color or "line")
        top = y + h / 2 - len(rows) * 10 + 6
        self.text(x + w / 2, top, title, size, "ink", 600, mono=mono)
        self.lines(x + w / 2, top + 24, rows, 13.5, "soft" if not color else "ink", 20)

    def arrow(self, *points, color="arrow", dash=False, width=2.2):
        path = "M" + " L".join(f"{x} {y}" for x, y in points)
        self.out.append(f'<path d="{path}" fill="none" stroke="{self.t[color]}" stroke-width="{width}" '
                        f'stroke-linejoin="round" marker-end="url(#{color})"{" stroke-dasharray=\"7 5\"" if dash else ""}/>')

    def save(self, name, theme):
        marks = "".join(f'<marker id="{c}" viewBox="0 0 10 10" refX="8.5" refY="5" markerWidth="6.5" markerHeight="6.5" '
                        f'orient="auto-start-reverse"><path d="M0 0L10 5L0 10z" fill="{self.t[c]}"/></marker>'
                        for c in ("arrow", "blue", "purple", "green", "amber", "red"))
        (HERE / f"{name}-{theme}.svg").write_text(
            f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {self.w} {self.h}" width="{self.w}" height="{self.h}" '
            f'font-family="{FONT}" role="img" aria-label="{escape(self.title)}">\n<title>{escape(self.title)}</title>\n'
            f'<defs>{marks}</defs>\n<rect width="{self.w}" height="{self.h}" rx="14" fill="{self.t["bg"]}"/>\n'
            + "\n".join(self.out) + "\n</svg>\n")


def overview(t):
    s = Svg(1160, 330, "The server sends the file to the box, the box sends picture and sound over HDMI to the receiver and the TV", t)
    s.card(24, 110, 190, 120, "Media server", ["Jellyfin, Emby,", "Plex or Silo"])
    s.box(330, 34, 330, 262, "card", "blue", 14)
    s.text(495, 66, "TV box with CoreELEC", 17, "ink", 700)
    s.card(352, 84, 286, 56, "Moonfin", ["menus, controls, subtitles"], "purple", 15.5)
    s.card(352, 152, 286, 56, "The player", ["reads the file, keeps time"], "purple", 15.5)
    s.card(352, 220, 286, 56, "Amlogic decoder", ["4K HEVC, H.264, AV1"], "blue", 15.5)
    s.card(770, 110, 160, 120, "Receiver", ["decodes Atmos", "and DTS-HD"], "green")
    s.card(1000, 110, 136, 120, "TV", ["Dolby Vision,", "HDR10+, HLG"], "green")
    s.arrow((214, 170), (326, 170), color="blue")
    s.lines(271, 136, ["the file,", "as it is"], 13)
    s.arrow((660, 170), (766, 170), color="green")
    s.lines(714, 136, ["HDMI,", "untouched"], 13)
    s.arrow((930, 170), (996, 170), color="green")
    s.lines(580 + 268, 266, ["No receiver? The box goes straight to the TV."], 13)
    return s


def steps(t):
    s = Svg(1160, 236, "Five steps: prepare the box, get the repository, build, install, play", t)
    data = [("1", "Prepare the box", ["CoreELEC 22,", "network, SSH"], "On the box", "green"),
            ("2", "Get this repository", ["git clone,", "box.conf, check"], "On your computer", "blue"),
            ("3", "Build", ["./moonfin build", "about 5 minutes"], "On your computer", "blue"),
            ("4", "Install", ["./moonfin install", "starts by itself"], "On your computer", "blue"),
            ("5", "Play", ["add your server,", "choose a film"], "On the TV", "green")]
    for i, (n, title, rows, where, c) in enumerate(data):
        x = 20 + i * 228
        s.box(x, 44, 208, 158, "card", c, 12)
        s.out.append(f'<circle cx="{x + 104}" cy="44" r="19" fill="{s.t[c]}"/>')
        s.text(x + 104, 50.5, n, 18, "bg", 700)
        s.text(x + 104, 95, title, 16.5, "ink", 650)
        for j, row in enumerate(rows):
            s.text(x + 104, 121 + j * 20, row, 13.5, "soft", mono=row.startswith("./"))
        s.text(x + 104, 184, where, 12.5, c, 600)
        if i < 4:
            s.arrow((x + 209, 123), (x + 227, 123))
    return s


def architecture(t):
    s = Svg(1160, 560, "Moonfin draws through flutter-pi and plays through libmoonfin_aml; both use the drivers in CoreELEC's kernel", t)
    s.card(290, 24, 580, 74, "Moonfin", ["written in Flutter, changed by app/patches"], "purple", 19)
    s.arrow((440, 98), (300, 158), color="purple")
    s.arrow((720, 98), (860, 158), color="purple")
    s.text(255, 130, "menus, controls, text subtitles", 13.5, "soft", anchor="middle")
    s.text(925, 130, "play, pause, jump, choose a track", 13.5, "soft", anchor="middle")
    s.box(60, 162, 480, 146, "card", "blue")
    s.text(300, 190, "flutter-pi", 18, "ink", 650)
    s.text(300, 212, "shell/patches, shell/plugin", 13, "soft", mono=True)
    for i, (a, b) in enumerate((("Remote", "keys"), ("HDMI-CEC", "TV, volume"), ("Player link", "play, pause"))):
        s.card(80 + i * 150, 230, 140, 60, a, [b], None, 14.5)
    s.box(620, 162, 480, 146, "card", "blue")
    s.text(860, 190, "libmoonfin_aml", 18, "ink", 650)
    s.text(860, 212, "player/", 13, "soft", mono=True)
    for i, (a, b) in enumerate((("Read", "FFmpeg"), ("Picture", "decoder, HDR"), ("Sound", "untouched, PCM"))):
        s.card(640 + i * 150, 230, 140, 60, a, [b], None, 14.5)
    s.arrow((502, 260), (616, 260), color="blue", dash=True)
    s.arrow((300, 308), (300, 366), color="blue")
    s.arrow((860, 308), (860, 366), color="blue")
    s.text(312, 342, "graphics layer", 13.5, "soft", anchor="start")
    s.text(872, 342, "video layer and sound", 13.5, "soft", anchor="start")
    s.box(60, 370, 1040, 90, "green_bg", "green")
    s.text(580, 402, "CoreELEC's kernel", 18, "ink", 650)
    s.text(580, 426, "display driver, video decoder, Dolby Vision, sound", 14, "ink")
    s.text(580, 447, "kernel/patches (optional)", 13, "soft", mono=True)
    s.arrow((580, 460), (580, 500), color="green")
    s.card(470, 504, 220, 40, "HDMI", [], None, 16)
    return s


def layers(t):
    s = Svg(1160, 440, "What the TV gets from a Dolby Vision title, with and without the Dolby Vision module", t)
    s.text(150, 34, "In the file", 15, "soft", 600)
    s.text(575, 34, "On the box", 15, "soft", 600)
    s.text(1010, 34, "On the TV", 15, "soft", 600)
    s.card(24, 54, 252, 74, "Base layer", ["the HDR10 picture"], "blue")
    s.card(24, 142, 252, 74, "Dolby Vision data", ["a recipe for every scene"], "purple")
    s.card(24, 230, 252, 74, "Second layer", ["only in profile 7"], "purple")
    s.box(420, 54, 310, 250, "card", "purple", dash=False)
    s.text(575, 158, "With dovi.ko", 18, "ink", 650)
    s.lines(575, 184, ["everything is put together", "for your TV"], 14)
    for y in (91, 179, 267):
        s.arrow((276, y), (416, y), color="blue" if y == 91 else "purple")
    s.arrow((730, 179), (876, 179), color="purple")
    s.card(880, 134, 256, 90, "Dolby Vision", ["the full picture"], "purple", 19)
    s.box(420, 332, 310, 80, "card", "line", dash=True)
    s.text(575, 366, "Without the module", 17, "ink", 650)
    s.text(575, 390, "only the base layer is used", 14, "soft")
    s.arrow((24, 91), (10, 91), (10, 372), (416, 372), color="blue", dash=True)
    s.arrow((730, 372), (876, 372), color="blue")
    s.card(880, 328, 256, 88, "HDR10", ["wrong colours with profile 5"], "blue", 19)
    return s


def address(t):
    s = Svg(1160, 300, "A box in input 1 of a receiver that is in input 2 of the TV has the HDMI address 2.1.0.0", t)
    def device(x, w, name, sub, ports, active, color):
        s.box(x, 60, w, 150, "card", color)
        s.text(x + w / 2, 96, name, 18, "ink", 650)
        s.text(x + w / 2, 119, sub, 13.5, "soft")
        for i in range(ports):
            on = i + 1 == active
            px = x + w / 2 - ports * 27 + i * 54 + 4
            s.box(px, 146, 46, 40, f"{color}_bg" if on else "bg", color if on else "line", 7)
            s.text(px + 23, 172, str(i + 1), 16, "ink" if on else "soft", 700 if on else 400)
    device(30, 280, "TV", "0.0.0.0", 4, 2, "green")
    device(440, 280, "Receiver", "2.0.0.0", 4, 1, "blue")
    s.card(850, 60, 280, 150, "TV box", ["2.1.0.0"], "purple", 18)
    s.arrow((440, 235), (147, 235), (147, 192), color="green")
    s.arrow((850, 235), (503, 235), (503, 192), color="blue")
    s.out.append(f'<path d="M440 210V235M850 210V235" stroke="{s.t["arrow"]}" stroke-width="0"/>')
    s.text(295, 262, "in input 2 of the TV", 14, "soft")
    s.text(680, 262, "in input 1 of the receiver", 14, "soft")
    s.text(990, 262, "so its address is 2.1.0.0", 14, "ink", 600)
    s.text(580, 34, "Every number says which input to follow, starting at the TV", 15, "soft")
    return s


def live(t):
    s = Svg(1160, 330, "When the server changes the source of a live channel, the player joins the new clock to the old one", t)
    s.text(24, 48, "What the server sends", 15, "soft", 600, "start")
    s.card(24, 64, 520, 62, "Source A", ["its clock says 0:01:15"], "blue", 16)
    s.card(560, 64, 576, 62, "Source B", ["its clock says 4:17:20, and it may have other tracks"], "amber", 16)
    s.arrow((552, 40), (552, 150), color="red", dash=True)
    s.text(566, 46, "the server changes the source", 13.5, "red", 600, "start")
    s.text(24, 184, "What the player does", 15, "soft", 600, "start")
    s.box(24, 200, 1112, 62, "green_bg", "green")
    s.text(284, 228, "0:01:15", 16, "ink", 650)
    s.text(848, 228, "0:01:16, 0:01:17 ...", 16, "ink", 650)
    s.text(580, 251, "one clock that runs on", 13.5, "ink")
    s.lines(24, 292, ["The decoder and the sound output are opened again only if the new source needs it. The log shows each change on a line that begins with live:"], 13.5, anchor="start")
    return s


def flash(t):
    s = Svg(1160, 360, "The box starts kernel.img; CoreELEC's own kernel stays beside it as kernel.stock", t)
    s.box(24, 30, 520, 300, "card", "line")
    s.text(284, 62, "The boot partition, /flash", 16, "ink", 650)
    s.card(54, 84, 460, 66, "kernel.img", ["the kernel with the fixes, which starts"], "green", 16, True)
    s.card(54, 164, 460, 66, "kernel.stock", ["CoreELEC's own, kept for the way back"], "blue", 16, True)
    s.card(54, 244, 460, 66, "SYSTEM", ["CoreELEC itself, not touched"], None, 16, True)
    s.card(700, 84, 436, 66, "A normal start", ["uses kernel.img"], "green", 16)
    s.card(700, 164, 436, 66, "./moonfin kernel remove", ["puts CoreELEC's kernel back"], "blue", 15, True)
    s.card(700, 244, 436, 66, "A start from a USB stick", ["your way in if kernel.img does not start"], "amber", 16)
    s.arrow((514, 117), (696, 117), color="green")
    s.arrow((696, 190), (518, 190), color="blue")
    s.arrow((696, 277), (608, 277), (608, 212), (518, 212), color="amber", dash=True)
    return s


for draw in (overview, steps, architecture, layers, address, live, flash):
    for theme in THEMES:
        draw(theme).save(draw.__name__, theme)
