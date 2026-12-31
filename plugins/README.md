# Plugins

A plugin is a directory in `plugins/plugins` with its platform-independent code, tests, render tests and a
`plugin.json`:

```json
{
  "description": "What the plugin does",
  "backends": ["vulkan", "metal"],
  "libraries": ["rapidjson"]
}
```

`backends` (default: all) and `libraries` (default: none) are optional. `libraries` names the header-only libraries of
the repository that the plugin uses, which the Android wrapper adds to its include path with the definitions their
targets set, such as `RAPIDJSON_HAS_STDSTRING=1`; Bazel needs them in the plugin's `deps` as well, and CMake gets them from mbgl-core. Everything else follows from the directory name `<id>`: the code is
`shared/cpp/*.cpp` with the header `shared/include/<id with underscores>.hpp` and the function
`mln_<id with underscores>_register`.

The builds follow the directory too. CMake builds every plugin (`mln_plugin` in `plugins/CMakeLists.txt`) and the
`BUILD.bazel` of a plugin only calls `mln_plugin()` (`plugins/plugin.bzl`). `tests/*.test.cpp` are googletest tests, and
a test in `tests/host` that needs the host runs with the plugin API tests on Vulkan. The render tests are the plugin's
own with `render-tests/manifest.json`, or else the repository's tests of the built-in layer types that the plugin
implements, without the tests in `render-tests/ignores.json`.

A plugin cannot register a layer type with the name of a built-in one, so the layer types of the plugins here are named
`org.maplibre.<name>`. A layer type `org.maplibre.<type>` implements the built-in layer type `<type>`: its render tests
are the repository's tests of `<type>`, run with the plugin's layer type in its place, which checks that the plugin
renders like the built-in layer.

`plugins/android` and `plugins/ios` hold the Android and the iOS wrapper of each plugin. They are generated: after
changing a `plugin.json` or `plugins/tools/templates`, run

```sh
node plugins/tools/generate.ts
```

A plugin is released on its own, as `plugin-<id>-v<version>`, by the `plugin-release` workflow. Its inputs are the
plugin, its version and, for each platform to release, the SDK release that the wrapper is built for. The plugin API
keeps no ABI between SDK releases yet, so a plugin is known to work only with those releases. The release also holds
`<Product>Plugin-v<version>-LICENSE.md`, such as `GltfLayerPlugin-v<version>-LICENSE.md`, the licenses of the plugin and
of the libraries that it carries, which `plugins/tools/plugin-license.sh` writes. The workflow publishes the release
once every asset is uploaded.

On Android the release holds the wrapper as an AAR, such as `GltfLayerPlugin-android-v<version>.aar`, built against the
SDK release from Maven Central. The AAR declares no dependency on the SDK: an app adds it next to an SDK flavor with the
plugin API of that release, such as `org.maplibre.gl:android-sdk-opengl-with-plugin-api`, and registers the plugin with
`GltfLayerPlugin.register()` after `MapLibre.getInstance()`.

On iOS the release holds the wrapper as a static XCFramework, such as `GltfLayerPlugin-ios-v<version>.xcframework.zip`,
built only when `include/mln/plugin/plugin_api.h` is the one of the SDK release. An app that links
`MapLibre.static.plugins.xcframework.zip` or `MapLibre.dynamic.plugins.xcframework.zip` of that release links it as well
and registers the plugin with `try GltfLayerPlugin.registerPlugin()` after `import GltfLayer`.

Build them locally, after `git submodule update --init vendor/rapidjson plugins/plugins/<id>`, with

```sh
bash plugins/tools/build-android-aar.sh gltf-layer 13.9.0 build/GltfLayerPlugin.aar
bash plugins/tools/build-ios-xcframework.sh gltf-layer 7.2.0 build/GltfLayerPlugin.xcframework.zip
```

`plugins/demo/android` and `plugins/demo/ios` are demo apps. They list their demos themselves and register the plugins
through their wrappers. Build the iOS app with
`bazel build //plugins/demo/ios:PluginDemo --//:renderer=metal --//:plugins=true`.
