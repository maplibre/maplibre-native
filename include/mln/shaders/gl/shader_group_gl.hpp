#pragma once

#include <mln/gfx/shader_group.hpp>
#include <mln/shaders/gl/shader_info.hpp>
#include <mln/shaders/program_parameters.hpp>
#include <mln/shaders/shader_source.hpp>

#include <string_view>
#include <vector>

namespace mln {
namespace gl {

/// The shader group of one built-in shader. One class serves all of them: it is given the
/// shader's sources and tables, so its code is not compiled again for every shader.
class ShaderGroupGL final : public gfx::ShaderGroup {
public:
    /// A built-in shader's sources and tables, which are static data.
    struct Sources {
        std::string_view name;
        const char* vertex;
        const char* fragment;
        const std::vector<shaders::UniformBlockInfo>& uniformBlocks;
        const std::vector<shaders::TextureInfo>& textures;
        const std::vector<shaders::AttributeInfo>& attributes;
    };

    template <shaders::BuiltIn ShaderID>
    static Sources sourcesOf() noexcept {
        using Source = shaders::ShaderSource<ShaderID, gfx::Backend::Type::OpenGL>;
        using Info = shaders::ShaderInfo<ShaderID, gfx::Backend::Type::OpenGL>;
        return {Source::name, Source::vertex, Source::fragment, Info::uniformBlocks, Info::textures, Info::attributes};
    }

    ShaderGroupGL(const ProgramParameters& programParameters, shaders::BuiltIn shaderID, const Sources& sources);
    ~ShaderGroupGL() noexcept override = default;

    gfx::ShaderPtr getOrCreateShader(gfx::Context& context,
                                     const StringIDSetsPair& propertiesAsUniforms,
                                     std::string_view firstAttribName) override;

private:
    ProgramParameters programParameters;
    Sources sources;
};

} // namespace gl
} // namespace mln
