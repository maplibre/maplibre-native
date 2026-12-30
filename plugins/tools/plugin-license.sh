#!/bin/bash
# Prints the license of a released plugin, plugins/plugins/<plugin>: the license of MapLibre Native, then those of the
# libraries that the plugin's binaries carry, its own in plugins/plugins/<plugin>/vendor and the libraries of the
# repository that its plugin.json names. It fails when one of them has no license file, for example because its
# submodule is not checked out.
#
#   bash plugins/tools/plugin-license.sh <plugin>
#
# For example: bash plugins/tools/plugin-license.sh gltf-layer > build/GltfLayerPlugin-LICENSE.md

set -euo pipefail

if [[ $# -ne 1 ]]; then
  echo "Usage: $0 <plugin>" >&2
  exit 1
fi

plugin=$1
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
directory=plugins/plugins/$plugin
if [[ ! -f $directory/plugin.json ]]; then
  echo "error: $plugin is not a plugin in plugins/plugins" >&2
  exit 1
fi

fail() {
  echo "error: $1 has no license file; check it out with git submodule update --init vendor/rapidjson $directory" >&2
  exit 1
}

# The license files directly in a directory, such as LICENSE or license.txt.
licenses_in() {
  [[ -d $1 ]] || return 0
  find "$1" -maxdepth 1 -type f -iname 'license*' | sort
}

licenses=()
if [[ -d $directory/vendor ]]; then
  # A library in vendor/<library> holds its license, unless vendor holds the licenses itself, as LICENSE-<name>.
  shared=$(licenses_in "$directory/vendor")
  while IFS= read -r library; do
    own=$(licenses_in "$library")
    [[ -n $own || -n $shared ]] || fail "$library"
    while IFS= read -r file; do licenses+=("$file"); done <<< "$own"
  done < <(find "$directory/vendor" -mindepth 1 -maxdepth 1 -type d | sort)
  while IFS= read -r file; do licenses+=("$file"); done <<< "$shared"
fi
while IFS= read -r library; do
  [[ -n $library ]] || continue
  own=$(licenses_in "vendor/$library")
  [[ -n $own ]] || fail "vendor/$library"
  while IFS= read -r file; do licenses+=("$file"); done <<< "$own"
done < <(node -p "(JSON.parse(require('fs').readFileSync('$directory/plugin.json', 'utf8')).libraries ?? []).join('\n')")

cat LICENSE.md
# Bash 3.2, the one of macOS, takes an empty array for an unset variable.
for file in ${licenses[@]+"${licenses[@]}"}; do
  [[ -n $file ]] || continue
  printf '\n---\n\n### %s\n\n```\n' "$file"
  cat "$file"
  # Close the block on its own line when the file does not end with a newline.
  [[ -z $(tail -c 1 "$file") ]] || echo
  printf '```\n'
done
