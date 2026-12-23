#!/bin/bash
# On the computer: renders a HyperFrames project on the NAS.   render.sh <project directory> <out.mp4> <root@NAS> [nas-film options]
set -e; [ $# -ge 3 ] || { sed -n 2p "$0"; exit 2; }
P=$1 O=$2 N=$3; shift 3; T=$(mktemp); trap 'rm -f "$T"' EXIT
node "$(dirname "$0")/hf-page.mjs" "$P" "$T"
# the page goes in and the film comes out through one connection each; the work files stay on the data partition if there is one
D=$(ssh "$N" 'mktemp -d -p "$(mountpoint -q /srv/data && [ -w /srv/data ] && echo /srv/data || echo /dev/shm)" nas-film.XXXXXX')
trap 'rm -f "$T"; ssh "$N" "rm -r -- $D"' EXIT
ssh "$N" "cat > $D/film.html" < "$T"; ssh "$N" "nas-film $D/film.html $D/film.mp4 ${*@Q}"; ssh "$N" "cat $D/film.mp4" > "$O"; ls -l "$O"
