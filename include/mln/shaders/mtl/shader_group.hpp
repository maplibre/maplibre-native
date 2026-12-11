#pragma once

#include <mln/gfx/shader_group.hpp>
#include <mln/shaders/mtl/common.hpp>
#include <mln/shaders/mtl/shader_program.hpp>
#include <mln/shaders/program_parameters.hpp>
#include <mln/shaders/shader_source.hpp>
#include <mln/util/containers.hpp>

#include <span>
#include <string>
#include <string_view>

namespace mln {
namespace mtl {

/// The shader group of one built-in shader. One class serves all of them: it is given the
/// shader's sources and tables, so its code is not compiled again for every shader.
class ShaderGroup final : public gfx::ShaderGroup {
public:
    /// A built-in shader's sources and tables, which are static data.
    struct Sources {
        const char* name;
        const char* prelude;
        const char* source;
        const char* vertexMainFunction;
        const char* fragmentMainFunction;
        std::span<const shaders::AttributeInfo> attributes;
        std::span<const shaders::AttributeInfo> instanceAttributes;
        std::span<const shaders::TextureInfo> textures;
    };

    template <shaders::BuiltIn ShaderID>
    static Sources sourcesOf() noexcept {
        using Source = shaders::ShaderSource<ShaderID, gfx::Backend::Type::Metal>;
        return {Source::name,
                Source::prelude,
                Source::source,
                Source::vertexMainFunction,
                Source::fragmentMainFunction,
                Source::attributes,
                Source::instanceAttributes,
                Source::textures};
    }

    ShaderGroup(const ProgramParameters& programParameters, shaders::BuiltIn shaderID, const Sources& sources);
    ~ShaderGroup() noexcept override = default;

    gfx::ShaderPtr getOrCreateShader(gfx::Context& gfxContext,
                                     const StringIDSetsPair& propertiesAsUniforms,
                                     std::string_view firstAttribName) override;

private:
    using DefinesMap = mln::unordered_map<std::string, std::string>;
    static void addAdditionalDefines(const StringIDSetsPair& propertiesAsUniforms, DefinesMap& additionalDefines);

    ProgramParameters programParameters;
    shaders::BuiltIn shaderID;
    Sources sources;
};

} // namespace mtl
} // namespace mln
