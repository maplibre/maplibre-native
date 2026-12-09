// The translation unit that carries the implementation of the vendored tinygltf v3. Its C sources are compiled as
// part of this C++ unit, so the plugin needs no C toolchain setup. Images are never decoded, so stb is not used.
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#endif
#define TINYGLTF3_IMPLEMENTATION
#include <tinygltf/tiny_gltf_v3.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
