#pragma once
/* One place to pull in OpenGL ES 2 (console) or desktop GL 2.1 (preview build). */
#if defined(__ORBIS__)
#include <orbisGl.h>
#include <GLES2/gl2.h>
#elif defined(__APPLE__)
#define GL_SILENCE_DEPRECATION 1
#include <OpenGL/gl.h>
#else
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
#endif
