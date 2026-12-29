/* Draws recorded frames with OpenGL 4.1 or OpenGL ES 3.2. Both eyes are drawn by one instanced draw into the two
   halves of a shared target; clip distances keep each eye in its own half. */
#include "list.h"
#include "gl.h"
#include "font.h"
#include <math.h>

int g_eye_w = 1280, g_eye_h = 1360;
static GLuint flat_fbo, eyes_fbo, copy_fbo, vbo, ibo, batch_ubo, view_ubo, data_tex, vaos[LAYOUTS], samplers[256];
static int data_rows;
static struct { GLuint id; int w, h; } tex[MAXTEX];
static GLuint progs[MAXPROG];
#define SCOPE_SIZE 384
static GLuint ui_prog, edge_prog, ui_vao, ui_vbo, empty_vao, font_tex, screen_fbo, screen_tex, scope_fbo, scope_tex, hud_fbo, hud_tex;

typedef struct { float view[16], scope_proj[16], portal[8][4], cut_plane[4]; s32 mode[4]; } ViewUbo;

static GLuint compile(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    const char *parts[3] = { SHADER_HEAD, type == GL_VERTEX_SHADER ? SHADER_CLIP : "", src };
    glShaderSource(s, 3, parts, 0); glCompileShader(s);
    GLint ok; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[4096]; glGetShaderInfoLog(s, sizeof log, 0, log); fprintf(stderr, "%s\n%s\n", src, log); exit(6); }
    return s;
}

static GLuint link(const char *vs, const char *fs) {
    GLuint p = glCreateProgram(), v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs);
    glAttachShader(p, v); glAttachShader(p, f);
    glLinkProgram(p);
    glDeleteShader(v); glDeleteShader(f);
    GLint ok; glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char log[4096]; glGetProgramInfoLog(p, sizeof log, 0, log); fprintf(stderr, "link: %s\n", log); exit(6); }
    return p;
}

static GLuint program(u32 i) {
    if (progs[i]) return progs[i];
    GLuint p = link(g_source[i].vs, g_source[i].fs);
    glUseProgram(p);
    static const GLint units[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
    glUniform1iv(glGetUniformLocation(p, "tx"), 8, units);
    glUniform1i(glGetUniformLocation(p, "data"), 8);
    glUniformBlockBinding(p, glGetUniformBlockIndex(p, "Batch"), 0);
    glUniformBlockBinding(p, glGetUniformBlockIndex(p, "View"), 1);
    return progs[i] = p;
}

static void target(GLuint *fbo, int w, int h) {
    GLuint color, depth;
    glGenFramebuffers(1, fbo); glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
    glGenTextures(1, &color); glBindTexture(GL_TEXTURE_2D, color);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    glGenRenderbuffers(1, &depth); glBindRenderbuffer(GL_RENDERBUFFER, depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, w, h);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

static const char ui_vs[] = "layout(location=0) in vec3 pos; layout(location=1) in vec2 uv; layout(location=2) in vec4 col; uniform mat4 m; out vec2 t; out vec4 c;\n"
    "void main(){ t=uv; c=col; gl_Position=m*vec4(pos,1.0); gl_Position.y=-gl_Position.y; }\n";
static const char ui_fs[] = "precision highp float; in vec2 t; in vec4 c; out vec4 frag; uniform sampler2D tx; uniform int picture;\n"
    "void main(){ if(picture==1) frag=vec4(texture(tx,t).rgb,1.0); else if(picture==2){ vec4 s=texture(tx,t); frag=vec4(s.rgb*c.rgb,s.a*c.a); } else frag = t.x<0.0 ? c : vec4(c.rgb,c.a*texture(tx,t).r); }\n";
static const char edge_vs[] = "uniform vec4 fov; out vec2 t;\n"
    "void main(){ vec2 u=vec2(gl_VertexID==1?2.0:0.0, gl_VertexID==2?2.0:0.0); gl_Position=vec4(u*2.0-1.0,0.0,1.0); t=mix(vec2(-fov.x,fov.z),vec2(fov.y,-fov.w),u); }\n";
static const char edge_fs[] = "precision highp float; in vec2 t; out vec4 frag; uniform float amount;\n"
    "void main(){ float r=mix(1.5,0.35,amount); frag=vec4(0.0,0.0,0.0,smoothstep(r,r+0.3,length(t))); }\n";

static void picture(GLuint *t, GLint kind, int w, int h, GLenum format, const void *px) {
    glGenTextures(1, t); glBindTexture(GL_TEXTURE_2D, *t);
    glTexImage2D(GL_TEXTURE_2D, 0, kind, w, h, 0, format, GL_UNSIGNED_BYTE, px);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

static void overlay_init(void) {
    ui_prog = link(ui_vs, ui_fs); edge_prog = link(edge_vs, edge_fs);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    picture(&font_tex, GL_R8, FONT_W, FONT_H, GL_RED, font_bits);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    picture(&screen_tex, GL_RGBA8, EFB_W * FLAT_SCALE, 480 * FLAT_SCALE, GL_RGBA, 0);
    glGenFramebuffers(1, &screen_fbo); glBindFramebuffer(GL_FRAMEBUFFER, screen_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, screen_tex, 0);
    picture(&scope_tex, GL_RGBA8, SCOPE_SIZE, SCOPE_SIZE, GL_RGBA, 0);
    glGenFramebuffers(1, &scope_fbo); glBindFramebuffer(GL_FRAMEBUFFER, scope_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, scope_tex, 0);
    GLuint scope_depth;
    glGenRenderbuffers(1, &scope_depth); glBindRenderbuffer(GL_RENDERBUFFER, scope_depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, SCOPE_SIZE, SCOPE_SIZE);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, scope_depth);
    picture(&hud_tex, GL_RGBA8, EFB_W * FLAT_SCALE, 480 * FLAT_SCALE, GL_RGBA, 0);
    glGenFramebuffers(1, &hud_fbo); glBindFramebuffer(GL_FRAMEBUFFER, hud_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, hud_tex, 0);
    GLuint hud_depth;
    glGenRenderbuffers(1, &hud_depth); glBindRenderbuffer(GL_RENDERBUFFER, hud_depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, EFB_W * FLAT_SCALE, 480 * FLAT_SCALE);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, hud_depth);
    glClearColor(0, 0, 0, 0); glClearDepthf(1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glGenVertexArrays(1, &empty_vao); glGenVertexArrays(1, &ui_vao); glGenBuffers(1, &ui_vbo);
    glBindVertexArray(ui_vao); glBindBuffer(GL_ARRAY_BUFFER, ui_vbo);
    for (GLuint i = 0; i < 3; i++) glEnableVertexAttribArray(i);
    glVertexAttribPointer(0, 3, GL_FLOAT, 0, sizeof(UiVertex), (void *)0);
    glVertexAttribPointer(1, 2, GL_FLOAT, 0, sizeof(UiVertex), (void *)12);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, 1, sizeof(UiVertex), (void *)20);
}

void gpu_init(void) {
    glActiveTexture(GL_TEXTURE0);
    target(&flat_fbo, EFB_W * FLAT_SCALE, EFB_H * FLAT_SCALE);
    if (g_vr) { target(&eyes_fbo, 2 * g_eye_w, g_eye_h); overlay_init(); }
    glGenFramebuffers(1, &copy_fbo);
    glGenBuffers(1, &vbo); glGenBuffers(1, &ibo); glGenBuffers(1, &batch_ubo); glGenBuffers(1, &view_ubo);
    glGenTextures(1, &data_tex);
    static const GLenum wrap[4] = { GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT, GL_REPEAT };
    static const GLenum minf[8] = { GL_NEAREST, GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST_MIPMAP_LINEAR, GL_NEAREST, GL_LINEAR, GL_LINEAR_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR };
    glGenSamplers(256, samplers);
    for (u32 i = 0; i < 256; i++) {
        glSamplerParameteri(samplers[i], GL_TEXTURE_WRAP_S, (GLint)wrap[i & 3]);
        glSamplerParameteri(samplers[i], GL_TEXTURE_WRAP_T, (GLint)wrap[i >> 2 & 3]);
        glSamplerParameteri(samplers[i], GL_TEXTURE_MAG_FILTER, i >> 4 & 1 ? GL_LINEAR : GL_NEAREST);
        glSamplerParameteri(samplers[i], GL_TEXTURE_MIN_FILTER, (GLint)minf[i >> 5]);
    }
}

static u32 at_int(GLuint i, GLint n, GLenum t, u32 stride, u32 at) {
    glEnableVertexAttribArray(i); glVertexAttribIPointer(i, n, t, (GLsizei)stride, (void *)(uintptr_t)at); return at + (t == GL_UNSIGNED_INT ? 4u : 1u) * (u32)n;
}
static u32 at_flt(GLuint i, GLint n, u32 stride, u32 at) {
    glEnableVertexAttribArray(i); glVertexAttribPointer(i, n, GL_FLOAT, 0, (GLsizei)stride, (void *)(uintptr_t)at); return at + 4 * (u32)n;
}
static u32 at_col(GLuint i, u32 stride, u32 at) {
    glEnableVertexAttribArray(i); glVertexAttribPointer(i, 4, GL_UNSIGNED_BYTE, 1, (GLsizei)stride, (void *)(uintptr_t)at); return at + 4;
}

u32 layout_stride(u32 l) {
    return 16 + (l & AT_PM ? 4u : 0) + (l & AT_NRM ? 12u : 0) + (l & AT_NBT ? 24u : 0) + (l & AT_C0 ? 4u : 0) + (l & AT_C1 ? 4u : 0) + (l & AT_TM ? 8u : 0) + (l >> AT_TC_SHIFT) * 16;
}

/* render.c writes attributes in this order. */
static void bind_layout(u32 l) {
    if (vaos[l]) { glBindVertexArray(vaos[l]); return; }
    glGenVertexArrays(1, &vaos[l]); glBindVertexArray(vaos[l]);
    glBindBuffer(GL_ARRAY_BUFFER, vbo); glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
    u32 s = layout_stride(l), at = at_flt(0, 3, s, 0);
    at = at_int(1, 1, GL_UNSIGNED_INT, s, at);
    if (l & AT_PM) at = at_int(2, 4, GL_UNSIGNED_BYTE, s, at);
    if (l & AT_NRM) at = at_flt(3, 3, s, at);
    if (l & AT_NBT) { at = at_flt(4, 3, s, at); at = at_flt(5, 3, s, at); }
    if (l & AT_C0) at = at_col(6, s, at);
    if (l & AT_C1) at = at_col(7, s, at);
    if (l & AT_TM) { at = at_int(8, 4, GL_UNSIGNED_BYTE, s, at); at = at_int(9, 4, GL_UNSIGNED_BYTE, s, at); }
    for (u32 i = 0; i < l >> AT_TC_SHIFT; i++) at = at_flt(10 + i, 4, s, at);
}

static void buffer(GLenum kind, GLuint id, const Blob *b) {
    glBindBuffer(kind, id);
    glBufferData(kind, b->n ? b->n : 16, 0, GL_STREAM_DRAW);
    if (b->n) glBufferSubData(kind, 0, b->n, b->p);
}

static void load(const List *l) {
    glBindVertexArray(0);
    buffer(GL_ARRAY_BUFFER, vbo, &l->vtx);
    buffer(GL_ELEMENT_ARRAY_BUFFER, ibo, &l->idx);
    buffer(GL_UNIFORM_BUFFER, batch_ubo, &l->batch);
    int rows = (int)(l->consts.n / 16 + 1023) / 1024;
    glActiveTexture(GL_TEXTURE8); glBindTexture(GL_TEXTURE_2D, data_tex);
    if (rows > data_rows) {
        data_rows = rows * 2;
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 1024, data_rows, 0, GL_RGBA, GL_FLOAT, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    if (rows) glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1024, rows, GL_RGBA, GL_FLOAT, l->consts.p);
}

static void upload(const Cmd *c, const u8 *px) {
    GLuint *id = &tex[c->up.tex].id;
    if (!*id) glGenTextures(1, id);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, *id);
    px += c->up.at;
    for (u32 i = 0; i < c->up.levels; i++) {
        u32 w = c->up.w >> i ? c->up.w >> i : 1, h = c->up.h >> i ? c->up.h >> i : 1;
        glTexImage2D(GL_TEXTURE_2D, (GLint)i, GL_RGBA8, (GLsizei)w, (GLsizei)h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        px += w * h * 4;
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, c->up.levels - 1);
    tex[c->up.tex].w = 0;
}

static void forget(void) {
    for (u32 i = 0; i < MAXTEX; i++) if (tex[i].id) glDeleteTextures(1, &tex[i].id);
    memset(tex, 0, sizeof tex);
}

void gpu_skip(const List *l) {
    const Cmd *c = (const Cmd *)l->cmd.p, *end = (const Cmd *)(l->cmd.p + l->cmd.n);
    for (; c < end; c++) if (c->op == C_UPLOAD) upload(c, l->px.p); else if (c->op == C_RESET) forget();
}

/* Both eyes' copies share one texture, side by side like the target. */
static void copy(const Cmd *c, int eyes, GLuint fbo) {
    Rect r = c->copy.r;
    int w = r.w >> c->copy.half, h = r.h >> c->copy.half;
    glActiveTexture(GL_TEXTURE0);
    GLuint *id = &tex[c->copy.tex].id;
    if (!*id) glGenTextures(1, id);
    glBindTexture(GL_TEXTURE_2D, *id);
    if (tex[c->copy.tex].w != w * eyes || tex[c->copy.tex].h != h) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w * eyes, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        tex[c->copy.tex].w = w * eyes; tex[c->copy.tex].h = h;
    }
    glDisable(GL_SCISSOR_TEST); glColorMask(1, 1, 1, 1);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, copy_fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *id, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    for (int e = 0; e < eyes; e++)
        glBlitFramebuffer(e * g_eye_w + r.x, r.y, e * g_eye_w + r.x + r.w, r.y + r.h, e * w, 0, (e + 1) * w, h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glEnable(GL_SCISSOR_TEST);
}

static const Draw *set;     /* the draw whose state OpenGL has, if any */

static void draw(const Draw *d, int eyes, int fixed_view, int alpha_out) {
    static const GLenum fn[8] = { GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS };
    static const GLenum sf[8] = { GL_ZERO, GL_ONE, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA };
    static const GLenum df[8] = { GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA };
    static const GLenum prims[3] = { GL_TRIANGLES, GL_LINES, GL_POINTS };
    const Draw *o = set;
    set = d;
    if (!o || d->prog != o->prog) glUseProgram(program(d->prog));
    if (!o || d->layout != o->layout) bind_layout(d->layout);
    if (!o || d->batch != o->batch) glBindBufferRange(GL_UNIFORM_BUFFER, 0, batch_ubo, d->batch, sizeof(Batch));
    for (u32 i = 0; i < 8; i++) if (d->tex[i] != NO_TEXTURE) {
        if (!o || d->tex[i] != o->tex[i]) { glActiveTexture(GL_TEXTURE0 + i); glBindTexture(GL_TEXTURE_2D, tex[d->tex[i]].id); }
        if (!o || o->tex[i] == NO_TEXTURE || d->sampler[i] != o->sampler[i]) glBindSampler(i, samplers[d->sampler[i]]);
    }
    if (!fixed_view) {
        if (!o || memcmp(&d->view, &o->view, sizeof d->view)) glViewport(d->view.x, d->view.y, d->view.w, d->view.h);
        if (!o || memcmp(&d->scissor, &o->scissor, sizeof d->scissor)) glScissor(d->scissor.x, d->scissor.y, d->scissor.w, d->scissor.h);
    }
    if (!o || d->znear != o->znear || d->zfar != o->zfar) glDepthRangef(d->znear, d->zfar);
    if (!o || d->cull != o->cull) {
        if (d->cull) { glEnable(GL_CULL_FACE); glCullFace(d->cull == 1 ? GL_BACK : GL_FRONT); } else glDisable(GL_CULL_FACE);
    }
    if (!o || d->ztest != o->ztest || d->zfunc != o->zfunc || d->zwrite != o->zwrite) {
        if (d->ztest) { glEnable(GL_DEPTH_TEST); glDepthFunc(fn[d->zfunc]); glDepthMask(d->zwrite); } else glDisable(GL_DEPTH_TEST);
    }
    int pt = alpha_out;
    u8 amask = pt ? (d->color ? 1 : d->alpha) : d->alpha;
    if (!o || d->color != o->color || d->alpha != o->alpha) glColorMask(d->color, d->color, d->color, amask);
    if (!o || d->blend != o->blend || d->src != o->src || d->dst != o->dst) {
        if (d->blend == 2) { glEnable(GL_BLEND); glBlendEquation(GL_FUNC_REVERSE_SUBTRACT); glBlendFunc(GL_ONE, GL_ONE); }
        else if (d->blend) {
            glEnable(GL_BLEND); glBlendEquation(GL_FUNC_ADD);
            if (pt) glBlendFuncSeparate(sf[d->src], df[d->dst], GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            else glBlendFunc(sf[d->src], df[d->dst]);
        } else glDisable(GL_BLEND);
    }
    glDrawElementsInstancedBaseVertex(prims[d->prim], (GLsizei)d->count, GL_UNSIGNED_SHORT, (void *)(uintptr_t)d->index, eyes, (GLint)(d->vertex / layout_stride(d->layout)));
}

/* Column-major matrix taking view space at pose A to view space at pose B. */
static void between(const Pose *a, const Pose *b, float *m) {
    memset(m, 0, 64);
    m[15] = 1;
    for (int i = 0; i < 3; i++) for (int k = 0; k < 3; k++) {
        for (int j = 0; j < 3; j++) m[4 * k + i] += b->m[i][j] * a->m[k][j];
        m[12 + i] += b->m[i][k] * (a->p[k] - b->p[k]);
    }
}

/* Tracking space to one eye's clip space. */
static void eye_matrix(const List *l, const Pose *head, int e, float *m) {
    Fov f = l->fov[e];
    float w = f.left + f.right, h = f.up + f.down, n = 0.05f, view[3][4];
    for (int i = 0; i < 3; i++) {
        view[i][3] = i ? 0 : -l->eye_x[e];
        for (int k = 0; k < 3; k++) { view[i][k] = head->m[i][k]; view[i][3] -= head->m[i][k] * head->p[k]; }
    }
    for (int k = 0; k < 4; k++) {
        m[4 * k] = 2 / w * view[0][k] + (f.right - f.left) / w * view[2][k];
        m[4 * k + 1] = 2 / h * view[1][k] + (f.up - f.down) / h * view[2][k];
        m[4 * k + 2] = -view[2][k] - (k == 3 ? 2 * n : 0);
        m[4 * k + 3] = -view[2][k];
    }
}

static void triangles(const List *l, const Pose *head, GLuint t, int is_picture, const UiVertex *v, u32 n) {
    glUseProgram(ui_prog); glBindVertexArray(ui_vao);
    glBindBuffer(GL_ARRAY_BUFFER, ui_vbo); glBufferData(GL_ARRAY_BUFFER, n * sizeof *v, v, GL_STREAM_DRAW);
    glActiveTexture(GL_TEXTURE0); glBindSampler(0, 0); glBindTexture(GL_TEXTURE_2D, t);
    glUniform1i(glGetUniformLocation(ui_prog, "picture"), is_picture);
    glEnable(GL_SCISSOR_TEST);
    for (int e = 0; e < 2; e++) {
        float m[16];
        eye_matrix(l, head, e, m);
        glUniformMatrix4fv(glGetUniformLocation(ui_prog, "m"), 1, 0, m);
        glViewport(e * g_eye_w, 0, g_eye_w, g_eye_h);
        glScissor(e * g_eye_w, 0, g_eye_w, g_eye_h);
        glDrawArrays(GL_TRIANGLES, 0, (GLsizei)n);
    }
    glDisable(GL_SCISSOR_TEST);
}

/* Renders a single-eye magnified view of the 3D world along the scope barrel into scope_tex. */
static void scope_pass(const List *l) {
    Pose cam = l->scope.pose;
    for (int i = 0; i < 3; i++) cam.p[i] -= l->scope.clip * cam.m[2][i];
    ViewUbo vu = { 0 };
    between(&l->head, &cam, vu.view);
    float s = 2.4f * l->scope.zoom, n = 0.08f, f = 500.0f;
    vu.scope_proj[0] = s; vu.scope_proj[5] = s;
    vu.scope_proj[10] = -n / (f - n); vu.scope_proj[11] = -1.0f; vu.scope_proj[14] = -f * n / (f - n);
    vu.mode[0] = 1;
    glBindBuffer(GL_UNIFORM_BUFFER, view_ubo);
    glBufferData(GL_UNIFORM_BUFFER, sizeof vu, &vu, GL_STREAM_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, view_ubo);
    glActiveTexture(GL_TEXTURE8); glBindTexture(GL_TEXTURE_2D, data_tex);
    glBindFramebuffer(GL_FRAMEBUFFER, scope_fbo);
    glViewport(0, 0, SCOPE_SIZE, SCOPE_SIZE);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(1, 1, 1, 1); glDepthMask(1); glDepthRangef(0, 1);
    glClearColor(0.05f, 0.07f, 0.10f, 1); glClearDepthf(1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glFrontFace(GL_CCW);
    set = 0;
    const Cmd *c = (const Cmd *)l->cmd.p, *end = (const Cmd *)(l->cmd.p + l->cmd.n);
    for (; c < end; c++) {
        if (c->op != C_DRAW) continue;
        const Batch *b = (const Batch *)(l->batch.p + c->d.batch);
        if (!b->flags[1] || c->d.zfar < 0.5f) continue;
        draw(&c->d, 1, 1, 0);
    }
    drop_depth();
    glColorMask(1, 1, 1, 1); glDepthMask(1); glDisable(GL_CULL_FACE); glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND);
}

static void scope_overlay(const List *l, const Pose *head) {
    enum { SEG = 24 };
    const Pose *p = &l->scope.pose;
    float r = l->scope.radius;
    UiVertex disc[SEG * 3];
    for (int k = 0; k < SEG; k++) {
        float a0 = (float)k * 2 * (float)M_PI / SEG, a1 = (float)(k + 1) * 2 * (float)M_PI / SEG;
        float cx[3] = { 0, cosf(a0), cosf(a1) }, cy[3] = { 0, sinf(a0), sinf(a1) };
        for (int j = 0; j < 3; j++) {
            UiVertex *o = &disc[3 * k + j];
            for (int i = 0; i < 3; i++) o->p[i] = p->p[i] + r * (cx[j] * p->m[0][i] + cy[j] * p->m[1][i]);
            o->uv[0] = 0.5f + 0.5f * cx[j]; o->uv[1] = 0.5f - 0.5f * cy[j];
            o->c[0] = o->c[1] = o->c[2] = o->c[3] = 255;
        }
    }
    glDisable(GL_BLEND);
    triangles(l, head, scope_tex, 1, disc, SEG * 3);
    glEnable(GL_BLEND);

    /* Outer housing ring + crisp sniper crosshair lines slightly in front of the glass. */
    UiVertex rim[SEG * 6 + 6 * 6];
    u32 n = 0;
    float ro = r * 1.16f, ri = r * 0.98f, zoff = 0.0006f;
    for (int k = 0; k < SEG; k++) {
        float a0 = (float)k * 2 * (float)M_PI / SEG, a1 = (float)(k + 1) * 2 * (float)M_PI / SEG;
        float x0 = cosf(a0), y0 = sinf(a0), x1 = cosf(a1), y1 = sinf(a1);
        float px[4] = { ri * x0, ro * x0, ro * x1, ri * x1 };
        float py[4] = { ri * y0, ro * y0, ro * y1, ri * y1 };
        static const int tri[6] = { 0, 1, 2, 0, 2, 3 };
        for (int t = 0; t < 6; t++) {
            UiVertex *o = &rim[n++];
            for (int i = 0; i < 3; i++) o->p[i] = p->p[i] + px[tri[t]] * p->m[0][i] + py[tri[t]] * p->m[1][i] + zoff * p->m[2][i];
            o->uv[0] = -1; o->uv[1] = 0;
            o->c[0] = 16; o->c[1] = 20; o->c[2] = 26; o->c[3] = 255;
        }
    }
    /* Crosshair bars (thin central hairlines + thicker outer posts) + subtle red centre pip. */
    float t1 = r * 0.012f, t2 = r * 0.032f, gap = r * 0.42f;
    float bars[6][4] = {
        { -ri, -t1, ri, t1 }, { -t1, -ri, t1, ri },
        { -ri, -t2, -gap, t2 }, { gap, -t2, ri, t2 },
        { -t2, -ri, t2, -gap }, { -r * 0.022f, -r * 0.022f, r * 0.022f, r * 0.022f },
    };
    for (int b = 0; b < 6; b++) {
        float x0 = bars[b][0], y0 = bars[b][1], x1 = bars[b][2], y1 = bars[b][3];
        float px[4] = { x0, x1, x1, x0 }, py[4] = { y0, y0, y1, y1 };
        static const int tri[6] = { 0, 1, 2, 0, 2, 3 };
        for (int t = 0; t < 6; t++) {
            UiVertex *o = &rim[n++];
            for (int i = 0; i < 3; i++) o->p[i] = p->p[i] + px[tri[t]] * p->m[0][i] + py[tri[t]] * p->m[1][i] + (zoff + (b == 5 ? 0.0002f : 0)) * p->m[2][i];
            o->uv[0] = -1; o->uv[1] = 0;
            if (b == 5) { o->c[0] = 255; o->c[1] = 55; o->c[2] = 40; o->c[3] = 235; }
            else { o->c[0] = 10; o->c[1] = 12; o->c[2] = 14; o->c[3] = 225; }
        }
    }
    triangles(l, head, font_tex, 0, rim, n);
}

/* World-locked AR HUD display helpers: projects the offscreen transparent hud_tex onto
 * floating glass windows anchored around the stage in tracking space (never following the user's head). */
static Pose hud_pose(float px, float py, float pz, float yaw_deg, float pitch_deg) {
    float yr = yaw_deg * (3.14159265f / 180.0f), pr = pitch_deg * (3.14159265f / 180.0f);
    float cy = cosf(yr), sy = sinf(yr), cp = cosf(pr), sp = sinf(pr);
    return (Pose){ { px, py, pz }, {
        {  cy,       0.0f, -sy      },
        {  sy * sp,  cp,    cy * sp },
        {  sy * cp, -sp,    cy * cp },
    } };
}

static void hud_quad_verts(UiVertex out[6], const Pose *at, float x0, float y0, float x1, float y1, float z,
                           float u0, float v0, float u1, float v1, u32 col) {
    float xs[6] = { x0, x1, x1, x0, x1, x0 };
    float ys[6] = { y0, y0, y1, y0, y1, y1 };
    float us[6] = { u0, u1, u1, u0, u1, u0 };
    float vs[6] = { v1, v1, v0, v1, v0, v0 };
    for (int k = 0; k < 6; k++) {
        for (int i = 0; i < 3; i++)
            out[k].p[i] = at->p[i] + xs[k] * at->m[0][i] + ys[k] * at->m[1][i] + z * at->m[2][i];
        out[k].uv[0] = us[k]; out[k].uv[1] = vs[k];
        out[k].c[0] = (u8)(col >> 24); out[k].c[1] = (u8)(col >> 16);
        out[k].c[2] = (u8)(col >> 8);  out[k].c[3] = (u8)col;
    }
}

static void hud_draw_window(const List *l, const Pose *head, const Pose *at, float w, float h,
                            float u0, float v0, float u1, float v1, int framed) {
    float hw = 0.5f * w, hh = 0.5f * h;
    if (framed) {
        float pad = 0.014f, bar = 0.0055f;
        UiVertex bg[12];
        hud_quad_verts(bg + 0, at, -hw - pad, -hh - pad, hw + pad, hh + pad, 0.0f, -1.0f, 0.0f, -1.0f, 0.0f, 0x0c142092u);
        hud_quad_verts(bg + 6, at, -hw - pad,  hh + pad - bar, hw + pad, hh + pad, 0.0005f, -1.0f, 0.0f, -1.0f, 0.0f, 0xffd22ae0u);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        triangles(l, head, font_tex, 0, bg, 12);
    }
    UiVertex q[6];
    hud_quad_verts(q, at, -hw, -hh, hw, hh, 0.002f, u0, v0, u1, v1, 0xffffffffu);
    glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    triangles(l, head, hud_tex, 2, q, 6);
}

static void hud_overlay(const List *l, const Pose *head) {
    if (l->hud_cards) {
        /* 1. Top Scoreboard AR Window (Score, Lives, Time Dial, Bananas) floating above the far edge of the stage */
        Pose top = hud_pose(0.0f, 0.21f, -1.10f, 0.0f, -12.0f);
        hud_draw_window(l, head, &top, 0.88f, 0.20f, 0.04f, 0.00f, 0.96f, 0.28f, 1);

        /* 2. Front-Left Speedometer & Floor AR Card */
        Pose left = hud_pose(-0.54f, -0.18f, -1.02f, 22.0f, -10.0f);
        hud_draw_window(l, head, &left, 0.30f, 0.16f, 0.04f, 0.74f, 0.38f, 0.98f, 1);

        /* 3. Front-Right Live 3D Minimap AR Radar Card */
        Pose right = hud_pose(0.54f, -0.15f, -1.02f, -22.0f, -10.0f);
        hud_draw_window(l, head, &right, 0.29f, 0.27f, 0.65f, 0.54f, 0.99f, 0.98f, 1);

        /* 4. Borderless Center Hologram (FLOOR X / START / READY / GO! / GOAL!! / FALL OUT / PAUSE) */
        Pose mid = hud_pose(0.0f, -0.02f, -0.96f, 0.0f, -8.0f);
        UiVertex banner[12];
        /* Preserve exact 640x480 aspect across both seamlessly joined center bands (excluding minimap corner) */
        float sx = 0.92f, sy = 0.69f; /* full 640x480 hologram footprint in meters */
        float x_l = (0.04f - 0.5f) * sx, x_m = (0.65f - 0.5f) * sx, x_r = (0.96f - 0.5f) * sx;
        float y_t = (0.5f - 0.28f) * sy, y_m = (0.5f - 0.54f) * sy, y_b = (0.5f - 0.74f) * sy;
        hud_quad_verts(banner + 0, &mid, x_l, y_m, x_r, y_t, 0.002f, 0.04f, 0.28f, 0.96f, 0.54f, 0xffffffffu);
        hud_quad_verts(banner + 6, &mid, x_l, y_b, x_m, y_m, 0.002f, 0.04f, 0.54f, 0.65f, 0.74f, 0xffffffffu);
        glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        triangles(l, head, hud_tex, 2, banner, 12);
    } else {
        /* Single world-locked transparent AR HUD panel (used in AR Panel mode & Party Minigames) */
        Pose pan = hud_pose(0.0f, -0.04f, -1.10f, 0.0f, -8.0f);
        hud_draw_window(l, head, &pan, 1.08f, 0.81f, 0.0f, 0.0f, 1.0f, 1.0f, 0);
    }
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
}

/* The parts of the picture that are not the game's: the floating screen, the scope lens, the vignette and the settings panel. */
#define SCREEN_AWAY 2.4f
#define SCREEN_HALF_W 1.4f
static void overlay(const List *l, const Pose *head, int again) {
    if (l->stereo && l->scope.active && !again) scope_pass(l);
    glBindFramebuffer(GL_FRAMEBUFFER, eyes_fbo);
    glDisable(GL_CULL_FACE); glDisable(GL_DEPTH_TEST); glDepthRangef(0, 1);
    if (!l->stereo) {
        glDisable(GL_BLEND); glDepthMask(1);
        glClearColor(0, 0, 0, 0); glClearDepthf(1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        UiVertex v[6];
        for (int i = 0; i < 6; i++) {
            int r = i == 1 || i == 2 || i == 4, b = i == 2 || i == 4 || i == 5;
            v[i] = (UiVertex){ { r ? SCREEN_HALF_W : -SCREEN_HALF_W, (b ? -0.75f : 0.75f) * SCREEN_HALF_W, -SCREEN_AWAY }, { (float)r, (float)b }, { 255, 255, 255, 255 } };
        }
        triangles(l, head, screen_tex, 1, v, 6);
    }
    glEnable(GL_BLEND); glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    if (l->stereo && l->hud_world) hud_overlay(l, head);
    if (l->stereo && l->scope.active) scope_overlay(l, head);
    if (l->vignette > 0.01f) {
        glUseProgram(edge_prog); glBindVertexArray(empty_vao);
        glUniform1f(glGetUniformLocation(edge_prog, "amount"), l->vignette);
        for (int e = 0; e < 2; e++) {
            glUniform4fv(glGetUniformLocation(edge_prog, "fov"), 1, &l->fov[e].left);
            glViewport(e * g_eye_w, 0, g_eye_w, g_eye_h);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
    }
    if (l->ui.n) triangles(l, head, font_tex, 0, (const UiVertex *)l->ui.p, l->ui.n / (u32)sizeof(UiVertex));
    glDisable(GL_BLEND);
}

static void present(const List *l, const Pose *head, GLuint fbo, int again, ShowFn show) {
    int w = EFB_W * FLAT_SCALE, h = 480 * FLAT_SCALE;
    glDisable(GL_SCISSOR_TEST); glColorMask(1, 1, 1, 1);
    if (g_vr) {
        if (!l->stereo && !again) {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo); glBindFramebuffer(GL_DRAW_FRAMEBUFFER, screen_fbo);
            glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
        overlay(l, head, again);
        glBindFramebuffer(GL_FRAMEBUFFER, eyes_fbo); drop_depth();
        fbo = eyes_fbo; w = 2 * g_eye_w; h = g_eye_h;
    }
    show(l, fbo, w, h);
}

void gpu_draw(const List *l, const Pose *head, int again, ShowFn show) {
    if (!show) {
        const Cmd *c = (const Cmd *)l->cmd.p, *end = (const Cmd *)(l->cmd.p + l->cmd.n);
        for (; c < end; c++) { if (c->op == C_UPLOAD) upload(c, l->px.p); else if (c->op == C_RESET) forget(); }
        return;
    }
    if (again && !l->stereo) { if (g_vr && l->shown) present(l, head, 0, 1, show); return; }
    int eyes = l->stereo ? 2 : 1;
    GLuint fbo = l->stereo ? eyes_fbo : flat_fbo;
    ViewUbo vu = { 0 };
    int pt = l->stereo && vr_passthrough();
    if (l->stereo) {
        /* Super Monkey Ball uses ~1 GC unit = 1 meter. Convert GC eye/world space to real AR meters:
         * - VIEW_DOLLHOUSE: Floating AR tabletop course (0.045 * scale -> 16m stage ~= 72cm wide!),
         *                   hovering at (0, -0.34m, -0.78m) and visually tilting up to +/-17 deg while driving full 23 deg physics!
         * - VIEW_WINDOW:    3D AR portal diorama (0.055 * scale) behind a z=-1.60m golden frame
         * - VIEW_VR:        Full-scale stereo VR inside the sky world (0.28) */
        float u_scale = l->dollhouse_scale > 0.05f ? l->dollhouse_scale : 1.0f;
        float base_s = 0.045f;
        if (l->view_mode == VIEW_DOLLHOUSE && l->cam_stationary && l->stage_radius > 1.0f) {
            /* Auto-fit larger courses (e.g. Floor 2 / Floor 3) comfortably into tabletop space (~96 cm span)
             * while keeping small stages like Floor 1 at full 0.045 tabletop scale. */
            float fit = 0.48f / l->stage_radius;
            if (fit < 0.016f) fit = 0.016f;
            if (fit > 0.045f) fit = 0.045f;
            base_s = fit;
        }
        float s = (l->view_mode == VIEW_DOLLHOUSE) ? (base_s * u_scale)
                : (l->view_mode == VIEW_WINDOW)    ? (0.055f * u_scale)
                : 0.28f;
        float pivot[3] = { 0.0f, 0.0f, (l->view_mode == VIEW_VR) ? 0.0f : -8.5f };
        float table[3] = { 0.0f, (l->view_mode == VIEW_DOLLHOUSE) ? -0.34f : (l->view_mode == VIEW_VR ? -0.45f : -0.05f),
                           (l->view_mode == VIEW_DOLLHOUSE) ? -0.78f : (l->view_mode == VIEW_WINDOW ? -1.85f : -1.40f) };
        memset(vu.view, 0, 64);
        vu.view[15] = 1.0f;
        if ((l->view_mode == VIEW_DOLLHOUSE || l->view_mode == VIEW_VR) && l->has_cam) {
            /* World-locked & Physically Tilting Floating AR Stage:
             * 1. V_world = cam_inv * V_eye  (recovers true level GC world coords)
             * 2. V_rel   = V_world - world_focus  (centers pivot under ball/course)
             * 3. V_stage = R_tilt(tilt_x, tilt_y) * R_yaw(-stage_yaw) * V_rel
             * 4. V_anchor = table + s * V_stage
             * 5. V_head   = head->m * (V_anchor - head->p) */
            float cy = cosf(-l->stage_yaw), sy = sinf(-l->stage_yaw);
            float ryaw[3][3] = {
                {  cy, 0.0f, sy },
                { 0.0f, 1.0f, 0.0f },
                { -sy, 0.0f, cy },
            };
            float max_tilt = (l->view_mode == VIEW_DOLLHOUSE) ? (17.0f * 3.14159265f / 180.0f) : 0.0f;
            float px = -l->tilt_y * max_tilt; /* +tilt_y -> far (-Z) edge tips DOWN */
            float rz = -l->tilt_x * max_tilt; /* +tilt_x -> right (+X) edge tips DOWN */
            float cpx = cosf(px), spx = sinf(px);
            float crz = cosf(rz), srz = sinf(rz);
            /* R_tilt = Rz(rz) * Rx(px) */
            float rtilt[3][3] = {
                { crz, -srz * cpx,  srz * spx },
                { srz,  crz * cpx, -crz * spx },
                { 0.0f, spx,        cpx       },
            };
            float m_stage[3][3];
            for (int i = 0; i < 3; i++)
                for (int k = 0; k < 3; k++)
                    m_stage[i][k] = rtilt[i][0] * ryaw[0][k] + rtilt[i][1] * ryaw[1][k] + rtilt[i][2] * ryaw[2][k];

            const float *ci = l->cam_inv;
            float ci_rel[3] = { ci[3] - l->world_focus[0], ci[7] - l->world_focus[1], ci[11] - l->world_focus[2] };
            float st_t[3];
            for (int i = 0; i < 3; i++)
                st_t[i] = table[i] + s * (m_stage[i][0] * ci_rel[0] + m_stage[i][1] * ci_rel[1] + m_stage[i][2] * ci_rel[2]) - head->p[i];

            /* M_hs = head->m * m_stage */
            float m_hs[3][3];
            for (int i = 0; i < 3; i++)
                for (int k = 0; k < 3; k++)
                    m_hs[i][k] = head->m[i][0] * m_stage[0][k] + head->m[i][1] * m_stage[1][k] + head->m[i][2] * m_stage[2][k];

            for (int i = 0; i < 3; i++) {
                for (int k = 0; k < 3; k++) {
                    float r = m_hs[i][0] * ci[k] + m_hs[i][1] * ci[4 + k] + m_hs[i][2] * ci[8 + k];
                    vu.view[4 * k + i] = r * s;
                }
                vu.view[12 + i] = head->m[i][0] * st_t[0] + head->m[i][1] * st_t[1] + head->m[i][2] * st_t[2];
            }
        } else {
            for (int i = 0; i < 3; i++) {
                float off_i = 0.0f;
                for (int k = 0; k < 3; k++) {
                    float r = 0.0f;
                    for (int j = 0; j < 3; j++) r += head->m[i][j] * l->head.m[k][j];
                    vu.view[4 * k + i] = r * s;
                    off_i += head->m[i][k] * (table[k] - s * pivot[k] - head->p[k]);
                }
                vu.view[12 + i] = off_i;
            }
        }
        if (l->view_mode == VIEW_WINDOW) {
            float hw = 0.85f * u_scale, hh = 0.64f * u_scale, wd = 1.60f;
            float wc[4][3] = { { -hw, -hh, -wd }, { hw, -hh, -wd }, { hw, hh, -wd }, { -hw, hh, -wd } };
            float vc[4][3];
            for (int k = 0; k < 4; k++) {
                for (int i = 0; i < 3; i++) {
                    vc[k][i] = 0;
                    for (int j = 0; j < 3; j++) vc[k][i] += head->m[i][j] * (wc[k][j] - head->p[j]);
                }
            }
            for (int e = 0; e < 2; e++) {
                float ex = l->eye_x[e];
                for (int k = 0; k < 4; k++) {
                    int kn = (k + 1) & 3;
                    float ax = vc[kn][0] - ex, ay = vc[kn][1], az = vc[kn][2];
                    float bx = vc[k][0]  - ex, by = vc[k][1],  bz = vc[k][2];
                    float nx = ay * bz - az * by;
                    float ny = az * bx - ax * bz;
                    float nz = ax * by - ay * bx;
                    float len = sqrtf(nx * nx + ny * ny + nz * nz);
                    if (len > 1e-6f) { nx /= len; ny /= len; nz /= len; }
                    vu.portal[e * 4 + k][0] = nx;
                    vu.portal[e * 4 + k][1] = ny;
                    vu.portal[e * 4 + k][2] = nz;
                    vu.portal[e * 4 + k][3] = -nx * ex;
                }
            }
            vu.mode[1] = 1;
        } else if (l->view_mode == VIEW_DOLLHOUSE && !l->hide_bg) {
            /* Only clip to a tabletop diorama box when the user explicitly turned AR Sky/BG ON.
             * When AR Sky/BG is Hidden (default), BgDraw is skipped so entire long courses float freely! */
            float R = 1.15f * u_scale;
            static const float dirs[4][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
            for (int k = 0; k < 4; k++) {
                float pa[3] = { table[0] - dirs[k][0] * R, table[1], table[2] - dirs[k][2] * R };
                float nv[3] = { 0, 0, 0 }, pv[3] = { 0, 0, 0 };
                for (int i = 0; i < 3; i++) {
                    for (int j = 0; j < 3; j++) {
                        nv[i] += head->m[i][j] * dirs[k][j];
                        pv[i] += head->m[i][j] * (pa[j] - head->p[j]);
                    }
                }
                float d = -(nv[0] * pv[0] + nv[1] * pv[1] + nv[2] * pv[2]);
                for (int e = 0; e < 2; e++) {
                    vu.portal[e * 4 + k][0] = nv[0];
                    vu.portal[e * 4 + k][1] = nv[1];
                    vu.portal[e * 4 + k][2] = nv[2];
                    vu.portal[e * 4 + k][3] = d;
                }
            }
            vu.mode[1] = 1;
        }
    } else {
        between(&l->head, head, vu.view);
    }
    glBindBuffer(GL_UNIFORM_BUFFER, view_ubo);
    glBufferData(GL_UNIFORM_BUFFER, sizeof vu, &vu, GL_STREAM_DRAW);
    if (!again) load(l);
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, view_ubo);
    glActiveTexture(GL_TEXTURE8); glBindTexture(GL_TEXTURE_2D, data_tex);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    if (l->stereo) { glColorMask(1, 1, 1, 1); glDepthMask(1); glClearColor(0, 0, 0, pt ? 0.0f : 1.0f); glClearDepthf(1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); }
    if (l->stereo && l->hud_world && !again) {
        glBindFramebuffer(GL_FRAMEBUFFER, hud_fbo);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(1, 1, 1, 1); glDepthMask(1); glClearColor(0, 0, 0, 0); glClearDepthf(1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    }
    glEnable(GL_SCISSOR_TEST); glFrontFace(GL_CCW);
    set = 0;
    for (GLuint i = 0; i < 8; i++) glEnable(GL_CLIP0 + i);
    GLuint cur_fbo = fbo;
    const Cmd *c = (const Cmd *)l->cmd.p, *end = (const Cmd *)(l->cmd.p + l->cmd.n);
    for (; c < end; c++) {
        if (c->op != C_DRAW) set = 0;
        switch (c->op) {
        case C_DRAW: {
            const Batch *b = (const Batch *)(l->batch.p + c->d.batch);
            if (l->stereo && l->hud_world && b->flags[3]) {
                if (!again) {
                    if (cur_fbo != hud_fbo) { glBindFramebuffer(GL_FRAMEBUFFER, hud_fbo); cur_fbo = hud_fbo; set = 0; }
                    draw(&c->d, 1, 0, 1);
                }
            } else {
                if (cur_fbo != fbo) { glBindFramebuffer(GL_FRAMEBUFFER, fbo); cur_fbo = fbo; set = 0; }
                draw(&c->d, eyes, 0, pt);
            }
            break;
        }
        case C_UPLOAD: if (!again) upload(c, l->px.p); break;
        case C_RESET: if (!again) forget(); break;
        case C_COPY:
            if (cur_fbo != fbo) { glBindFramebuffer(GL_FRAMEBUFFER, fbo); cur_fbo = fbo; set = 0; }
            copy(c, eyes, fbo);
            break;
        case C_CLEAR:
            if (cur_fbo != fbo) { glBindFramebuffer(GL_FRAMEBUFFER, fbo); cur_fbo = fbo; set = 0; }
            glColorMask(pt ? 1 : c->clear.color, pt ? 1 : c->clear.color, pt ? 1 : c->clear.color, pt ? 1 : c->clear.alpha);
            glDepthMask(c->clear.zwrite); glDepthRangef(0, 1);
            if (pt) glClearColor(0, 0, 0, 0);
            else glClearColor(c->clear.c[0], c->clear.c[1], c->clear.c[2], c->clear.c[3]);
            glClearDepthf(c->clear.z);
            glScissor(c->clear.r.x, c->clear.r.y, c->clear.r.w, c->clear.r.h);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            break;
        case C_SHOW:
            if (!show) break;
            if (cur_fbo != fbo) { glBindFramebuffer(GL_FRAMEBUFFER, fbo); cur_fbo = fbo; set = 0; }
            for (GLuint i = 0; i < 8; i++) glDisable(GL_CLIP0 + i);
            present(l, head, fbo, again, show);
            for (GLuint i = 0; i < 8; i++) glEnable(GL_CLIP0 + i);
            glBindBuffer(GL_UNIFORM_BUFFER, view_ubo);
            glBufferData(GL_UNIFORM_BUFFER, sizeof vu, &vu, GL_STREAM_DRAW);
            glBindBufferBase(GL_UNIFORM_BUFFER, 1, view_ubo);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo); cur_fbo = fbo; glEnable(GL_SCISSOR_TEST);
            break;
        }
    }
    for (GLuint i = 0; i < 8; i++) glDisable(GL_CLIP0 + i);
    for (GLuint i = 0; i < 8; i++) glBindSampler(i, 0);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_CULL_FACE); glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND);
    glDepthMask(1); glColorMask(1, 1, 1, 1);
}
