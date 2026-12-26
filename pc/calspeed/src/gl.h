// OpenGL ES 3.0's functions: the system's own on Android, OpenGL 4.1 core on the Mac (the same calls).
#pragma once
#if defined(__APPLE__)
#define GL_SILENCE_DEPRECATION
#include <OpenGL/gl3.h>
#define CS_GLSL "#version 410 core\n"
#else
#include <GLES3/gl3.h>
#define CS_GLSL "#version 300 es\nprecision highp float;\nprecision mediump sampler2D;\n"
#endif
