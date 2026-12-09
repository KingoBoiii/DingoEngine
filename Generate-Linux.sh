#!/bin/sh
cd "$(dirname "$0")" || exit 1
bash scripts/fetch-dingonet.sh || echo "DingoNet fetch failed: premake leaves the networking module and Hearthvale out." >&2
exec vendor/premake/bin/premake5 gmake "$@"
