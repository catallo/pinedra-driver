#!/bin/bash
# timidity.sh - The instruments the runtime's SDL2_mixer plays MIDI music with (its Timidity; Duke
# Nukem 3D's music): freepats, the General MIDI set of 2006-02-19 as Debian packs it (GPL 2 or
# later, with an exception for the music made with it: freepats-copyright.txt).
#
#     ports/runtime/timidity.sh WORKDIR
#
# Out: WORKDIR/timidity/ for the device's /media/fat/pinedra/timidity/ (33 MB): freepats/ (Tone_000,
# Drum_000), freepats-copyright.txt and timidity.cfg, the package's list of instruments with the
# device's folder in its first line. Since 2026-11-27 FreePats is the fallback: it has 72 of the 128
# General MIDI instruments (a part of a tune without its instrument is silent: Duke Nukem 3D's
# "Stalker" without its pad and synth strings), and EAWPats, which ports/launcher/pinedra_engine.py
# downloads with the first game that has MIDI music (pinedra/timidity/eawpats, eawpats.cfg), plays
# where it is there; settings.sh names the one for TIMIDITY_CFG, Pinedra Collection's player takes
# the same.
set -e
mkdir -p "$1"
W=$(cd "$1" && pwd)
DEB=freepats_20060219-3_all.deb
SUM=7dce8a1319f4d9d4e5b71f2a430c4f5f4805524c96fae052338665b2c205b6fb
[ -f "$W/$DEB" ] || curl -fsSL -o "$W/$DEB" "http://deb.debian.org/debian/pool/main/f/freepats/$DEB"
echo "$SUM  $W/$DEB" | sha256sum -c - > /dev/null || { echo "$DEB: not the file expected"; exit 1; }
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
dpkg-deb -x "$W/$DEB" "$T"
rm -rf "$W/timidity" && mkdir -p "$W/timidity"
cp -a "$T/usr/share/midi/freepats" "$W/timidity/freepats"
cp "$T/usr/share/doc/freepats/copyright" "$W/timidity/freepats-copyright.txt"
sed '1s|^dir .*|dir /media/fat/pinedra/timidity/freepats|' "$T/etc/timidity/freepats.cfg" > "$W/timidity/timidity.cfg"
head -1 "$W/timidity/timidity.cfg" | grep -q '^dir /media/fat/pinedra/timidity/freepats$' || { echo "timidity.cfg: no dir line"; exit 1; }
du -sh "$W/timidity"
