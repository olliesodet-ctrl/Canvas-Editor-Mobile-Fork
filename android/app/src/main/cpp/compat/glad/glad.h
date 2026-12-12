// Android: OpenGL ES 3 is linked directly, so there is nothing to load.
#pragma once
#include <GLES3/gl3.h>

typedef void* (*GLADloadproc)(const char* name);
inline int gladLoadGLLoader(GLADloadproc) { return 1; }

// The editor's shaders are written for desktop GLSL 3.30; this swaps in the ES header.
void canvasShaderSource(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths);
#define glShaderSource canvasShaderSource
