#!/bin/bash
# Builds the Android wrapper of a plugin, plugins/android/<plugin>, as a release AAR for all ABIs. It builds against a
# release of the SDK with the plugin API from Maven Central instead of the SDK in platform/android, so the AAR compiles
# against the plugin API header of that release.
#
#   bash plugins/tools/build-android-aar.sh <plugin> <sdk-version> <output.aar>
#
# For example: bash plugins/tools/build-android-aar.sh gltf-layer 13.9.0 build/GltfLayerPlugin.aar

set -euo pipefail

if [[ $# -ne 3 ]]; then
  echo "Usage: $0 <plugin> <sdk-version> <output.aar>" >&2
  exit 1
fi

plugin=$1
sdk_version=$2
output=$3
[[ $output = /* ]] || output="$PWD/$output"

root=$(cd "$(dirname "$0")/../.." && pwd)
if [[ ! -f "$root/plugins/android/$plugin/build.gradle.kts" ]]; then
  echo "error: plugins/android/$plugin does not exist: $plugin is not a plugin with an Android backend" >&2
  exit 1
fi

cd "$root/plugins/demo/android"
./gradlew -Pmaplibre.sdkVersion="$sdk_version" ":$plugin:assembleRelease"
mkdir -p "$(dirname "$output")"
cp "$root/plugins/android/$plugin/build/outputs/aar/$plugin-release.aar" "$output"
echo "$output"
