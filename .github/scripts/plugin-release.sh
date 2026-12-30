#!/bin/bash
# The release of one plugin of plugins/plugins on its own, for .github/workflows/plugin-release.yml.
#
#   .github/scripts/plugin-release.sh prepare <plugin> <version> <android-sdk-version>
#     Checks the inputs and prints the tag, the product (the name of the wrappers, such as GltfLayer) and whether the
#     release is a prerelease, as lines for GITHUB_OUTPUT.
#   .github/scripts/plugin-release.sh notes <plugin> <version> <android-sdk-version>
#     Prints the release notes.

set -euo pipefail

usage() {
  echo "Usage: $0 prepare|notes <plugin> <version> <android-sdk-version>" >&2
  exit 1
}

fail() {
  echo "::error::$1" >&2
  exit 1
}

# The name in the wrappers of a plugin, such as GltfLayer for gltf-layer, as in plugins/tools/templates/names.ts.
product() {
  perl -pe 's/(^|-)([a-z])/\U$2/g' <<< "$1"
}

check() {
  local plugin=$1 version=$2 android_sdk_version=$3
  if [[ ! $plugin =~ ^[a-z][a-z0-9]*(-[a-z0-9]+)*$ || ! -f "plugins/plugins/$plugin/plugin.json" ]]; then
    fail "$plugin is not a plugin in plugins/plugins"
  fi
  if [[ ! $version =~ ^[0-9]+\.[0-9]+\.[0-9]+(-pre.*)?$ ]]; then
    fail "Invalid version '$version'. Expected: X.Y.Z or X.Y.Z-pre*"
  fi
  if [[ ! $android_sdk_version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    fail "Invalid Android SDK version '$android_sdk_version'. Expected: X.Y.Z"
  fi
  if [[ ! -f "plugins/android/$plugin/build.gradle.kts" ]]; then
    fail "$plugin has no Android wrapper"
  fi
}

prepare() {
  local plugin=$1 version=$2
  echo "tag=plugin-$plugin-v$version"
  echo "product=$(product "$plugin")"
  if [[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then echo "prerelease=false"; else echo "prerelease=true"; fi
}

notes() {
  local plugin=$1 version=$2 android_sdk_version=$3 product
  product=$(product "$plugin")
  cat << EOF
The \`$plugin\` plugin, version $version, built from $(git rev-parse HEAD). \`${product}Plugin-v$version-LICENSE.md\`
holds the licenses of the plugin and of the libraries that it carries.

### Android

\`${product}Plugin-android-v$version.aar\` is built against MapLibre Android $android_sdk_version. Add it next to an SDK
flavor with the plugin API of that release, such as
\`org.maplibre.gl:android-sdk-opengl-with-plugin-api:$android_sdk_version\`, and call \`${product}Plugin.register()\`
after \`MapLibre.getInstance()\`. The plugin API keeps no ABI between SDK releases yet, so use that release of the SDK.
EOF
}

[[ $# -eq 4 ]] || usage
cd "$(dirname "$0")/../.."
command=$1
shift
case $command in
  prepare | notes)
    check "$@"
    "$command" "$@"
    ;;
  *) usage ;;
esac
