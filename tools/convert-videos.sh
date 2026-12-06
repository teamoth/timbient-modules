#!/bin/sh
# Timbient Modules: turns your videos into clips for the STAGE module (MPEG-1 .mpg, small, no sound), and puts them in
# the Timbient Modules folder in your Movies (Mac) or Videos (Linux) folder, where STAGE looks for them.
#
# It needs FFmpeg, a free converter: https://ffmpeg.org (on a Mac, with Homebrew: brew install ffmpeg).
# To use it: in Terminal, type  sh  and a space, drag this file in, then drag in your videos (or a folder of them),
# and press Return.

if ! command -v ffmpeg >/dev/null 2>&1; then
  echo "FFmpeg isn't installed. Get it from https://ffmpeg.org (on a Mac with Homebrew: brew install ffmpeg), then try again."
  exit 1
fi
if [ "$(uname)" = "Darwin" ]; then
  OUT="$HOME/Movies/Timbient Modules"
else
  VID="$(xdg-user-dir VIDEOS 2>/dev/null)"; [ -n "$VID" ] && [ "$VID" != "$HOME" ] || VID="$HOME/Videos"
  OUT="$VID/Timbient Modules"
fi
mkdir -p "$OUT"
if [ $# -eq 0 ]; then
  echo "Drag your videos (or a folder of them) in after the script's name, then press Return."
  exit 1
fi

one() {
  name="$(basename "$1")"; name="${name%.*}"
  echo "Converting $name ..."
  # 320 pixels wide is plenty (STAGE draws it as big pixels), 25 frames a second, no sound
  if ffmpeg -nostdin -loglevel error -y -i "$1" -an -vf "scale=320:-2:flags=area,fps=25" -c:v mpeg1video -q:v 4 -f mpeg "$OUT/$name.mpg"; then
    echo "  made $OUT/$name.mpg"
  else
    echo "  couldn't convert $1"
  fi
}

for f in "$@"; do
  if [ -d "$f" ]; then
    for g in "$f"/*; do
      case "$(echo "$g" | tr 'A-Z' 'a-z')" in
        *.mp4|*.mov|*.m4v|*.avi|*.mkv|*.webm|*.mts|*.mpg|*.mpeg|*.wmv|*.3gp) one "$g" ;;
      esac
    done
  elif [ -f "$f" ]; then
    one "$f"
  fi
done
echo "Done. The clips are in $OUT"
