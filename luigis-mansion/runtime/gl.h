#pragma once
#ifdef __APPLE__
#include <OpenGL/gl3.h>
#define glDepthRangef(a, b) glDepthRange(a, b)
#define glClearDepthf(a) glClearDepth(a)
#define GL_CLIP0 GL_CLIP_DISTANCE0
#define SHADER_HEAD "#version 410 core\n"
#define SHADER_CLIP ""
#define drop_depth()
#else
#include <GLES3/gl31.h>
#include <GLES2/gl2ext.h>
extern PFNGLDRAWELEMENTSINSTANCEDBASEVERTEXEXTPROC g_draw_from;   /* an extension until 3.2 */
#define glDrawElementsInstancedBaseVertex g_draw_from
#define GL_CLIP0 0x3000
#define SHADER_HEAD "#version 310 es\n"
/* Saves a tile-based chip from writing out depth that nothing reads. */
#define drop_depth() glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, (const GLenum[]){ GL_DEPTH_ATTACHMENT })
#define SHADER_CLIP "#extension GL_EXT_clip_cull_distance : require\n"
#endif
