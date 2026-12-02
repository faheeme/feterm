#!/bin/sh
# Render the Inno Setup wizard images from the SVGs in this folder, at the
# sizes Inno picks from for 100%, 150%, 200% and 250% display scaling:
#   wizard-{light,dark}-N.png   164x314 at 100% (Welcome and Finish pages)
#   small-N.png                 55x55 at 100% (top right of the other pages)
# Needs Docker; the PNGs are committed, so a normal build doesn't run this.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
docker run --rm -e OWNER="$(id -u):$(id -g)" -v "$here:/w" -w /w fedora:latest sh -c '
    dnf -q -y install librsvg2-tools dejavu-sans-fonts dejavu-sans-mono-fonts >/dev/null 2>&1
    for p in 100 150 200 250; do
        for v in light dark; do
            rsvg-convert -w $((164 * p / 100)) -h $((314 * p / 100)) wizard-$v.svg -o wizard-$v-$p.png
        done
        rsvg-convert -w $((55 * p / 100)) -h $((55 * p / 100)) small.svg -o small-$p.png
    done
    chown "$OWNER" *.png'
ls -l "$here"/*.png
