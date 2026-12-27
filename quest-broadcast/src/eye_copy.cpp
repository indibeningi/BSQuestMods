#include "eye_copy.hpp"
#include "log.hpp"
#include <GLES2/gl2ext.h>
#include <cstring>
#include <string>
#include <string_view>

namespace broadcast {
namespace {

constexpr std::array<GLenum, 6> switches{GL_SCISSOR_TEST, GL_BLEND, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_CULL_FACE, GL_RASTERIZER_DISCARD};

GLuint compile(GLenum type, std::string_view source) {
    const GLuint shader = glCreateShader(type);
    const auto* text = source.data();
    const auto size = static_cast<GLint>(source.size());
    glShaderSource(shader, 1, &text, &size);
    glCompileShader(shader);
    return shader;
}

GLuint link(bool layered) {
    const GLuint vertex = compile(GL_VERTEX_SHADER, R"(#version 300 es
uniform highp mat3 uWarp;
out highp vec3 vPosition;
void main() {
    vec2 corner = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    vPosition = uWarp * vec3(corner, 1.0);
    gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
})");
    const std::string type = layered ? "sampler2DArray" : "sampler2D", position = layered ? "vec3(vPosition.xy / vPosition.z, uLayer)" : "vPosition.xy / vPosition.z";
    const GLuint fragment = compile(GL_FRAGMENT_SHADER, "#version 300 es\nprecision mediump float;\nuniform mediump " + type + " uEye;\n"
        "uniform highp float uLayer;\nuniform bool uEncode;\nin highp vec3 vPosition;\nout vec4 color;\nvoid main() {\n"
        "    vec3 eye = texture(uEye, " + position + ").rgb;\n"
        "    color = vec4(uEncode ? pow(eye, vec3(1.0 / 2.2)) : eye, 1.0);\n}");
    const GLuint program = glCreateProgram();
    for (const auto shader : {vertex, fragment}) { glAttachShader(program, shader); glDeleteShader(shader); }
    glLinkProgram(program);
    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked) return program;
    char message[512] = "";
    glGetProgramInfoLog(program, sizeof message, nullptr, message);
    LOG_ERROR("Shader: %s", message);
    glDeleteProgram(program);
    return 0;
}

}

StateGuard::StateGuard() {
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &framebuffer_);
    glGetIntegerv(GL_CURRENT_PROGRAM, &program_);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vertices_);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active_);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &flat_);
    glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &layered_);
    glGetIntegerv(GL_SAMPLER_BINDING, &sampler_);
    glGetIntegerv(GL_VIEWPORT, viewport_);
    glGetBooleanv(GL_COLOR_WRITEMASK, color_);
    for (std::size_t i = 0; i < switches.size(); ++i) if ((enabled_[i] = glIsEnabled(switches[i]))) glDisable(switches[i]);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}
StateGuard::~StateGuard() {
    for (std::size_t i = 0; i < switches.size(); ++i) if (enabled_[i]) glEnable(switches[i]);
    glColorMask(color_[0], color_[1], color_[2], color_[3]);
    glViewport(viewport_[0], viewport_[1], viewport_[2], viewport_[3]);
    glBindSampler(0, sampler_);
    glBindTexture(GL_TEXTURE_2D_ARRAY, layered_);
    glBindTexture(GL_TEXTURE_2D, flat_);
    glActiveTexture(active_);
    glBindVertexArray(vertices_);
    glUseProgram(program_);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer_);
}

bool hasExtension(const char* name) {
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint i = 0; i < count; ++i) if (!std::strcmp(reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, i)), name)) return true;
    return false;
}

bool CopyProgram::open(bool layered) {
    id = link(layered);
    if (id == 0) return false;
    warp = glGetUniformLocation(id, "uWarp");
    layer = glGetUniformLocation(id, "uLayer");
    encode = glGetUniformLocation(id, "uEncode");
    glUseProgram(id);
    glUniform1i(glGetUniformLocation(id, "uEye"), 0);
    return true;
}
void CopyProgram::close() { glDeleteProgram(id); *this = {}; }

void EyeTexture::inspect(const EyeImage& eye) {
    if (!eye.scene && !detected) {
        for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i) {} // Earlier errors, which are not ours.
        glBindTexture(GL_TEXTURE_2D_ARRAY, eye.texture); // Fails if the texture is not an array.
        array = glGetError() == GL_NO_ERROR;
        detected = true;
    }
    layered = !eye.scene && array;
    // The game may change resolution between the menu and a level.
    glBindTexture(target(), eye.texture);
    glGetTexLevelParameteriv(target(), 0, GL_TEXTURE_WIDTH, &width);
    glGetTexLevelParameteriv(target(), 0, GL_TEXTURE_HEIGHT, &height);
    glGetTexLevelParameteriv(target(), 0, GL_TEXTURE_INTERNAL_FORMAT, &format);
}

GLuint copySampler(bool& skipsDecode) {
    GLuint sampler = 0;
    glGenSamplers(1, &sampler);
    glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glSamplerParameteri(sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glSamplerParameteri(sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    skipsDecode = hasExtension("GL_EXT_texture_sRGB_decode");
    if (skipsDecode) glSamplerParameteri(sampler, GL_TEXTURE_SRGB_DECODE_EXT, GL_SKIP_DECODE_EXT);
    return sampler;
}

void copyEye(const CopyProgram& program, const EyeTexture& eye, const EyeView& view, const Warp& warp, int x, int y, int width, int height) {
    const float textureWidth = static_cast<float>(eye.width), textureHeight = static_cast<float>(eye.height), zoneWidth = static_cast<float>(view.width), zoneHeight = static_cast<float>(view.height);
    glViewport(x, y, width, height);
    auto placed = warp; // From the eye region to the whole texture.
    for (std::size_t column = 0; column < 9; column += 3) {
        placed[column] = (static_cast<float>(view.x) * warp[column + 2] + zoneWidth * warp[column]) / textureWidth;
        placed[column + 1] = (static_cast<float>(view.y) * warp[column + 2] + zoneHeight * warp[column + 1]) / textureHeight;
    }
    glUniformMatrix3fv(program.warp, 1, GL_FALSE, placed.data());
    if (eye.layered) glUniform1f(program.layer, static_cast<float>(view.layer));
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

}
