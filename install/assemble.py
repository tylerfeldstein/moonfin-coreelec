#!/usr/bin/env python3
"""Put the finished parts together in build/release, which install.sh copies to the box as it is."""
import hashlib
import json
import re
import shutil
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
B = ROOT / 'build'
OUT = B / 'release'
LOCK = (ROOT / 'versions.lock').read_text()
FROM_REPO = {
    'input': ('shell/input', ('moonfin-input.sh', '99-moonfin-meson-ir.rules')),
    'bin': ('install', ('moonfin-run', 'moonfin-hdmi-watch')),
    'units': ('install', ('moonfin.service', 'moonfin-web.socket', 'moonfin-web.service', '10-moonfin-power-key.conf')),
    'web': ('web', ('server.py', 'kodi.py', 'moonfin.py', 'index.html')),
}
PROGRAMS = ('app/flutter-pi', 'input/moonfin-input.sh', 'bin/moonfin-run', 'bin/moonfin-hdmi-watch')


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def main():
    shutil.rmtree(OUT, ignore_errors=True)
    app = OUT / 'app'
    shutil.copytree(B / 'app-bundle', app, ignore=shutil.ignore_patterns('BUILD-INFO', 'SHA256SUMS'))
    for n in ('flutter-pi', 'libcec.so.8', 'keymap.conf', 'Compose'):
        shutil.copy2(B / 'shell' / n, app / n)
    shutil.copy2(B / 'flutter/runtime/libflutter_engine.so.release', app / 'libflutter_engine.so')
    shutil.copy2(B / 'flutter/runtime/icudtl.dat', app / 'icudtl.dat')
    subprocess.run(['docker', 'cp', '-L', 'moonfin-build:/build/player/libmoonfin_aml.so',
                    str(app / 'libmoonfin_aml.so')], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    pdf = next(app.rglob('libpdfium.so'), None)
    if pdf and pdf.parent != app:
        shutil.copy2(pdf, app / 'libpdfium.so')
    for d, (src, names) in FROM_REPO.items():
        (OUT / d).mkdir()
        for n in names:
            shutil.copy2(ROOT / src / n, OUT / d / n)
    for p in PROGRAMS:
        (OUT / p).chmod(0o755)

    tag, pin = re.search(r'^moonfin-core .* tag (\S+)\s+(\w{40})', LOCK, re.M).groups()
    engine = re.search(r'libflutter_engine\.so\.release (\w{64})\s+icudtl\.dat (\w{64})', LOCK).groups()
    if (sha(app / 'libflutter_engine.so'), sha(app / 'icudtl.dat')) != engine:
        raise SystemExit('this is not the Flutter engine versions.lock names')
    pubspec = (B / 'app-src/pubspec.yaml').read_text()
    version, number = re.search(r'^version: ([\d.]+)\+(\d+)', pubspec, re.M).groups()
    coreelec = re.search(r'^BUILD_ID="?(\w{40})', (B / 'sysroot/BOX-IDENTITY').read_text(), re.M)[1]
    (OUT / 'moonfin-version.json').write_text(json.dumps({
        'appName': 'Moonfin', 'packageName': 'org.moonfin.coreelec', 'version': version,
        'buildNumber': number}, indent=2) + '\n')
    info = [f'moonfin   {version}', f'coreelec  {coreelec}', f'source    {tag} {pin}']
    for title in ('shell', 'app-bundle'):
        info += ['', f'== {title}', (B / title / 'BUILD-INFO').read_text().rstrip()]
    (OUT / 'BUILD-INFO').write_text('\n'.join(info) + '\n')
    files = sorted(p for p in OUT.rglob('*') if p.is_file())
    (OUT / 'SHA256SUMS').write_text(''.join(f'{sha(p)}  {p.relative_to(OUT)}\n' for p in files))
    print(f'Moonfin {version} for CoreELEC {coreelec[:8]} is in {OUT.relative_to(ROOT)} ({len(files)} files)')


main()
