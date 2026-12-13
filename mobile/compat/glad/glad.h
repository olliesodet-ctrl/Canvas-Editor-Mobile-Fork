// Android and iOS: OpenGL ES 3 is linked directly, so there is nothing to load.
#pragma once
#ifdef CANVAS_IOS
#define GLES_SILENCE_DEPRECATION
#include <OpenGLES/ES3/gl.h>
#else
#include <GLES3/gl3.h>
#endif

typedef void* (*GLADloadproc)(const char* name);
inline int gladLoadGLLoader(GLADloadproc) { return 1; }

// The editor's shaders are written for desktop GLSL 3.30; this swaps in the ES header.
void canvasShaderSource(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths);
#define glShaderSource canvasShaderSource

#ifdef CANVAS_IOS
// iOS has no framebuffer 0: the screen is a framebuffer of our own
void canvasBindFramebuffer(GLenum target, GLuint framebuffer);
#define glBindFramebuffer canvasBindFramebuffer
#endif
