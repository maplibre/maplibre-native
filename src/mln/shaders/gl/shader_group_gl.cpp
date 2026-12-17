#include <mln/shaders/gl/shader_group_gl.hpp>

#include <mln/gl/context.hpp>
#include <mln/shaders/gl/shader_program_gl.hpp>
#include <mln/util/hash.hpp>

#include <stdexcept>
#include <string>

namespace mln {
namespace gl {

ShaderGroupGL::ShaderGroupGL(const ProgramParameters& programParameters_,
                             shaders::BuiltIn shaderID,
                             const Sources& sources_)
    : gfx::ShaderGroup(),
      programParameters(programParameters_.withProgramType(shaderID)),
      sources(sources_) {}

gfx::ShaderPtr ShaderGroupGL::getOrCreateShader(gfx::Context& context,
                                                const StringIDSetsPair& propertiesAsUniforms,
                                                std::string_view firstAttribName) {
    // We could cache these by key here to avoid creating a string key each time, but we
    // would need another mutex.  We could also push string IDs down into `ShaderGroup`.
    std::size_t seed = 0;
    mln::util::hash_combine(seed, propertyHash(propertiesAsUniforms));
    mln::util::hash_combine(seed, programParameters.getDefinesHash());
    const std::string shaderName = getShaderName(sources.name, seed);

    auto shader = get<gl::ShaderProgramGL>(shaderName);
    if (shader) {
        return shader;
    }

    // No match, we need to create the shader.
    std::string additionalDefines;
    additionalDefines.reserve(propertiesAsUniforms.first.size() * 48);
    for (const auto propertyName : propertiesAsUniforms.first) {
        // We expect the names to be prefixed by "a_", but we need just the base here.
        const auto* prefix = propertyName.data();
        if (prefix[0] == 'a' && prefix[1] == '_') {
            prefix += 2;
        }

        additionalDefines += "#define HAS_UNIFORM_u_";
        additionalDefines += prefix;
        additionalDefines += '\n';
    }

    auto& glContext = static_cast<gl::Context&>(context);
    shader = ShaderProgramGL::create(glContext,
                                     programParameters,
                                     firstAttribName,
                                     sources.uniformBlocks,
                                     sources.textures,
                                     sources.attributes,
                                     sources.vertex,
                                     sources.fragment,
                                     additionalDefines);
    if (!shader || !registerShader(shader, shaderName)) {
        throw std::runtime_error("Failed to register " + shaderName + " with shader group!");
    }
    return shader;
}

} // namespace gl
} // namespace mln
