#!/bin/sh
set -eu

if [ "$#" -ne 1 ] || [ ! -f "$1" ]; then
  echo "Usage: $0 IMAGE  (existing firmware file, isolated bench only)" >&2
  exit 2
fi

script_dir=$(CDPATH= cd -P "$(dirname "$0")" && pwd)
exec "${PYTHON:-python3}" "$script_dir/enter_canloader.py" -- "$1"
