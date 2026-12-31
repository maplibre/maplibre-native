#!/bin/bash
# The release of one plugin of plugins/plugins on its own, for .github/workflows/plugin-release.yml. A platform is
# released when its SDK version is given; an empty one skips it.
#
#   .github/scripts/plugin-release.sh prepare <plugin> <version> <android-sdk-version> <ios-sdk-version>
#     Checks the inputs and prints the tag, the product (the name of the wrappers, such as GltfLayer), whether the
#     release is a prerelease and the platforms to release, as lines for GITHUB_OUTPUT.
#   .github/scripts/plugin-release.sh notes <plugin> <version> <android-sdk-version> <ios-sdk-version>
#     Prints the release notes.

set -euo pipefail

usage() {
  echo "Usage: $0 prepare|notes <plugin> <version> <android-sdk-version> <ios-sdk-version>" >&2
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

# Checks the SDK version of a platform to release and that the plugin has its wrapper.
check_platform() {
  local plugin=$1 name=$2 sdk_version=$3 wrapper=$4
  [[ -n $sdk_version ]] || return 0
  if [[ ! $sdk_version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    fail "Invalid $name SDK version '$sdk_version'. Expected: X.Y.Z"
  fi
  if [[ ! -f $wrapper ]]; then
    fail "$plugin has no $name wrapper"
  fi
}

check() {
  local plugin=$1 version=$2 android_sdk_version=$3 ios_sdk_version=$4
  if [[ ! $plugin =~ ^[a-z][a-z0-9]*(-[a-z0-9]+)*$ || ! -f "plugins/plugins/$plugin/plugin.json" ]]; then
    fail "$plugin is not a plugin in plugins/plugins"
  fi
  if [[ ! $version =~ ^[0-9]+\.[0-9]+\.[0-9]+(-pre.*)?$ ]]; then
    fail "Invalid version '$version'. Expected: X.Y.Z or X.Y.Z-pre*"
  fi
  if [[ -z $android_sdk_version && -z $ios_sdk_version ]]; then
    fail "Give the Android or the iOS SDK version, or both"
  fi
  check_platform "$plugin" Android "$android_sdk_version" "plugins/android/$plugin/build.gradle.kts"
  check_platform "$plugin" iOS "$ios_sdk_version" "plugins/ios/$plugin/BUILD.bazel"
}

prepare() {
  local plugin=$1 version=$2 android_sdk_version=$3 ios_sdk_version=$4
  echo "tag=plugin-$plugin-v$version"
  echo "product=$(product "$plugin")"
  if [[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then echo "prerelease=false"; else echo "prerelease=true"; fi
  if [[ -n $android_sdk_version ]]; then echo "android=true"; else echo "android=false"; fi
  if [[ -n $ios_sdk_version ]]; then echo "ios=true"; else echo "ios=false"; fi
}

notes() {
  local plugin=$1 version=$2 android_sdk_version=$3 ios_sdk_version=$4 product
  product=$(product "$plugin")
  cat << EOF
The \`$plugin\` plugin, version $version, built from $(git rev-parse HEAD). The plugin API keeps no ABI between SDK
releases yet, so use the SDK release that each platform names. \`${product}Plugin-v$version-LICENSE.md\` holds the
licenses of the plugin and of the libraries that it carries.
EOF
  if [[ -n $android_sdk_version ]]; then
    cat << EOF

### Android

\`${product}Plugin-android-v$version.aar\` is built against MapLibre Android $android_sdk_version. Add it next to an SDK
flavor with the plugin API of that release, such as
\`org.maplibre.gl:android-sdk-opengl-with-plugin-api:$android_sdk_version\`, and call \`${product}Plugin.register()\`
after \`MapLibre.getInstance()\`.
EOF
  fi
  if [[ -n $ios_sdk_version ]]; then
    cat << EOF

### iOS

\`${product}Plugin-ios-v$version.xcframework.zip\` holds the static framework \`$product\`, built with the plugin API
of MapLibre iOS $ios_sdk_version. Link it with \`MapLibre.static.plugins.xcframework.zip\` or
\`MapLibre.dynamic.plugins.xcframework.zip\` of that release, and call \`try ${product}Plugin.registerPlugin()\` after
\`import $product\`.
EOF
  fi
}

[[ $# -eq 5 ]] || usage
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
