#pragma once
// GPU copy of the eye image, with its crop. Used by the broadcast and the preview.
#include "openxr_capture.hpp"
#include <GLES3/gl31.h>
#include <array>

namespace broadcast {

// Unity thinks it knows the state it left OpenGL in: everything has to be put back as it was.
class StateGuard {
    GLint framebuffer_, program_, vertices_, active_, flat_, layered_, sampler_, viewport_[4];
    GLboolean color_[4];
    std::array<GLboolean, 6> enabled_;

public:
    StateGuard();
    ~StateGuard();
};

struct CopyProgram {
    GLuint id = 0;
    GLint warp = -1, layer = -1, encode = -1;
    bool open(bool layered); // sampler2DArray or sampler2D.
    void close();
};

// What is known about the eye texture. Render thread only.
struct EyeTexture {
    bool detected = false, array = false, layered = false;
    int width = 0, height = 0, format = 0;
    void inspect(const EyeImage& eye); // Leaves it bound.
    GLenum target() const { return layered ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D; }
};

bool hasExtension(const char* name);
// `skipsDecode`: sRGB values are read without decoding, already as the video wants them.
GLuint copySampler(bool& skipsDecode);
// With the program already in use and its `encode` set.
void copyEye(const CopyProgram& program, const EyeTexture& eye, const EyeView& view, const Warp& warp, int x, int y, int width, int height);

}
