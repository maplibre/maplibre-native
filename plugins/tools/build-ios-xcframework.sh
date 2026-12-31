#!/bin/bash
# Builds the iOS wrapper of a plugin, plugins/ios/<plugin>, as a static XCFramework zip, to link with
# MapLibre.static.plugins.xcframework.zip or MapLibre.dynamic.plugins.xcframework.zip of an iOS release. The plugin
# compiles against include/mln/plugin/plugin_api.h of this checkout, so the script fails unless that header is the one of
# the release, the tag ios-v<sdk-version>.
#
#   bash plugins/tools/build-ios-xcframework.sh <plugin> <sdk-version> <output.zip>
#
# For example: bash plugins/tools/build-ios-xcframework.sh gltf-layer 7.2.0 build/GltfLayerPlugin.xcframework.zip

set -euo pipefail

if [[ $# -ne 3 ]]; then
  echo "Usage: $0 <plugin> <sdk-version> <output.zip>" >&2
  exit 1
fi

plugin=$1
sdk_version=$2
output=$3
[[ $output = /* ]] || output="$PWD/$output"

root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
if [[ ! -f "plugins/ios/$plugin/BUILD.bazel" ]]; then
  echo "error: plugins/ios/$plugin does not exist: $plugin is not a plugin with an iOS backend" >&2
  exit 1
fi
tag="ios-v$sdk_version"
if ! git rev-parse -q --verify "refs/tags/$tag" > /dev/null; then
  echo "error: no tag $tag, fetch it with git fetch origin tag $tag" >&2
  exit 1
fi
if ! git diff --quiet "$tag" -- include/mln/plugin/plugin_api.h; then
  echo "error: include/mln/plugin/plugin_api.h differs from the one of $tag" >&2
  exit 1
fi

# The licenses of MapLibre and of the libraries that the plugin carries, as LICENSE.md, as in MapLibre's own zips.
# Written first, as it fails when a library is not checked out.
licenses=$(mktemp -d)
trap 'rm -rf "$licenses"' EXIT
bash plugins/tools/plugin-license.sh "$plugin" > "$licenses/LICENSE.md"

flags=(--compilation_mode=opt --//:renderer=metal --//:plugins=true)
target=$(bazel query "${flags[@]}" "kind(apple_static_xcframework, //plugins/ios/$plugin:all)")
# The same flags as MapLibre.static, so that the application's dSYM covers the plugin.
bazel build "${flags[@]}" --copt=-g --copt=-Oz --strip=never "$target"
mkdir -p "$(dirname "$output")"
cp "$(bazel info --compilation_mode=opt bazel-bin)/plugins/ios/$plugin/${target#*:}.xcframework.zip" "$output"
chmod +w "$output"
(cd "$licenses" && zip -q "$output" LICENSE.md)
echo "$output"
