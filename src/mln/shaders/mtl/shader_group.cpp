#include <mln/shaders/mtl/shader_group.hpp>

#include <mln/mtl/context.hpp>
#include <mln/shaders/mtl/shader_program.hpp>
#include <mln/util/hash.hpp>
#include <mln/util/logging.hpp>

#include <cassert>

namespace mln {
namespace mtl {

namespace {
constexpr auto uniformPrefix = "HAS_UNIFORM_u_";
} // namespace

ShaderGroup::ShaderGroup(const ProgramParameters& programParameters_,
                         shaders::BuiltIn shaderID_,
                         const Sources& sources_)
    : programParameters(programParameters_),
      shaderID(shaderID_),
      sources(sources_) {}

void ShaderGroup::addAdditionalDefines(const StringIDSetsPair& propertiesAsUniforms, DefinesMap& additionalDefines) {
    additionalDefines.reserve(propertiesAsUniforms.first.size());
    for (const auto name : propertiesAsUniforms.first) {
        // We expect the names to be prefixed by "a_", but we need just the base here.
        const auto* base = (name[0] == 'a' && name[1] == '_') ? &name[2] : name.data();
        additionalDefines.insert(std::make_pair(std::string(uniformPrefix) + base, std::string()));
    }
}

gfx::ShaderPtr ShaderGroup::getOrCreateShader(gfx::Context& gfxContext,
                                              const StringIDSetsPair& propertiesAsUniforms,
                                              std::string_view /*firstAttribName*/) {
    std::size_t seed = 0;
    mln::util::hash_combine(seed, propertyHash(propertiesAsUniforms));
    mln::util::hash_combine(seed, programParameters.getDefinesHash());
    const std::string shaderName = getShaderName(sources.name, seed);

    auto shader = get<mtl::ShaderProgram>(shaderName);
    if (!shader) {
        DefinesMap additionalDefines;
        addAdditionalDefines(propertiesAsUniforms, additionalDefines);

        auto& context = static_cast<Context&>(gfxContext);
        const auto shaderSource = std::string(shaders::prelude) + sources.prelude + sources.source;
        shader = context.createProgram(shaderID,
                                       shaderName,
                                       shaderSource,
                                       sources.vertexMainFunction,
                                       sources.fragmentMainFunction,
                                       programParameters,
                                       additionalDefines);
        assert(shader);
        if (!shader || !registerShader(shader, shaderName)) {
            assert(false);
            Log::Error(Event::Shader, "Failed to register " + shaderName + " with shader group!");
            return nullptr;
        }

        for (const auto& attrib : sources.attributes) {
            if (!propertiesAsUniforms.second.count(attrib.id)) {
                shader->initVertexAttribute(attrib);
            }
        }
        for (const auto& attrib : sources.instanceAttributes) {
            if (!propertiesAsUniforms.second.count(attrib.id)) {
                shader->initInstanceAttribute(attrib);
            }
        }
        for (const auto& texture : sources.textures) {
            shader->initTexture(texture);
        }
    }
    return shader;
}

} // namespace mtl
} // namespace mln
