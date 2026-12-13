#!/usr/bin/env bash
set -euo pipefail
src=$(cd "$(dirname "$0")" && pwd -P)
if [[ $# -ne 1 ]]; then echo "usage: $0 NEW_WORKSPACE_PARENT" >&2; exit 2; fi
command -v repo >/dev/null
command -v git >/dev/null
mkdir -p "$1"
base=$(cd "$1" && pwd -P)
if [[ -e "$base/manifest.git" || -e "$base/kernel" || "$base" = *' '* ]]; then
 echo "Choose a new parent directory without spaces." >&2; exit 2
fi
git init -q --bare -b main "$base/manifest.git"
git --git-dir="$base/manifest.git" --work-tree="$src/manifest" add default.xml
git --git-dir="$base/manifest.git" --work-tree="$src/manifest" -c user.name="Local manifest" -c user.email=local@localhost commit -q -m 'Pin Google common-android17-6.18-lts at b725dd6b17fd'
mkdir "$base/kernel"
cd "$base/kernel"
repo init -u "file://$base/manifest.git" -b main --repo-rev=v2.71 --no-clone-bundle -q
repo manifest -o "$base/resolved.xml"
python3 - "$src/superproject.lock" "$base/resolved.xml" <<'PY'
from pathlib import Path
from xml.etree import ElementTree as E
import sys
p={l.split('\t')[1]:l.split()[2] for l in Path(sys.argv[1]).read_text().splitlines()}
q={e.get('path',e.get('name')): e.get('revision') for e in E.parse(sys.argv[2]).findall('project')}
if p!=q or len(p)!=58:raise SystemExit('Repo revision mismatch')
print('Verified 58 pinned revisions. No kernel source synced or built.')
PY
