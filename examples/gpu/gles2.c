// SPDX-License-Identifier: MIT
/*
 * gles2: render on the GPU with no display -- EGL on Mesa's surfaceless
 * platform, an OpenGL ES 2.0 context, a triangle drawn into an offscreen
 * framebuffer, and the pixels read back to prove the GPU drew them. Works
 * over SSH and with no monitor (Lima on Mali-450, Panfrost on Mali-G31/G52
 * and Mali-T860).
 *
 *   gles2 [out.ppm]
 *
 * Build: cc -O2 -Wall -o gles2 gles2.c -lEGL -lGLESv2
 */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 256
#define H 256

static GLuint shader(GLenum type, const char *src)
{
	GLuint s = glCreateShader(type);
	glShaderSource(s, 1, &src, NULL);
	glCompileShader(s);
	GLint ok = 0;
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[512];
		glGetShaderInfoLog(s, sizeof(log), NULL, log);
		fprintf(stderr, "shader: %s\n", log);
		exit(1);
	}
	return s;
}

int main(int argc, char **argv)
{
	PFNEGLGETPLATFORMDISPLAYEXTPROC get_display =
		(PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
	if (!get_display) {
		fprintf(stderr, "eglGetPlatformDisplayEXT missing\n");
		return 1;
	}
	EGLDisplay dpy = get_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	EGLint major, minor;
	if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &major, &minor)) {
		fprintf(stderr, "eglInitialize failed (0x%x)\n", eglGetError());
		return 1;
	}
	static const EGLint cfg_attr[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, 0, EGL_NONE };
	EGLConfig cfg;
	EGLint n = 0;
	if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || n < 1) {
		fprintf(stderr, "no GLES2 config\n");
		return 1;
	}
	eglBindAPI(EGL_OPENGL_ES_API);
	static const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
	if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
		fprintf(stderr, "context failed (0x%x)\n", eglGetError());
		return 1;
	}
	printf("EGL %d.%d  GL_RENDERER: %s\n         GL_VERSION:  %s\n", major, minor,
	       glGetString(GL_RENDERER), glGetString(GL_VERSION));

	/* An offscreen framebuffer to draw into. */
	GLuint fbo, rb;
	glGenFramebuffers(1, &fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glGenRenderbuffers(1, &rb);
	glBindRenderbuffer(GL_RENDERBUFFER, rb);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA4, W, H);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		fprintf(stderr, "framebuffer incomplete\n");
		return 1;
	}

	GLuint prog = glCreateProgram();
	glAttachShader(prog, shader(GL_VERTEX_SHADER,
		"attribute vec2 pos; attribute vec3 col; varying vec3 v;"
		"void main() { v = col; gl_Position = vec4(pos, 0.0, 1.0); }"));
	glAttachShader(prog, shader(GL_FRAGMENT_SHADER,
		"precision mediump float; varying vec3 v;"
		"void main() { gl_FragColor = vec4(v, 1.0); }"));
	glBindAttribLocation(prog, 0, "pos");
	glBindAttribLocation(prog, 1, "col");
	glLinkProgram(prog);
	GLint linked = 0;
	glGetProgramiv(prog, GL_LINK_STATUS, &linked);
	if (!linked) {
		char log[512];
		glGetProgramInfoLog(prog, sizeof(log), NULL, log);
		fprintf(stderr, "link: %s\n", log);
		return 1;
	}
	glUseProgram(prog);

	static const GLfloat verts[] = { 0.0f, 0.8f, 1, 0, 0,  -0.8f, -0.8f, 0, 1, 0,  0.8f, -0.8f, 0, 0, 1 };
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(GLfloat), verts);
	glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(GLfloat), verts + 2);
	glEnableVertexAttribArray(0);
	glEnableVertexAttribArray(1);
	glViewport(0, 0, W, H);
	glClearColor(0.1f, 0.1f, 0.1f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glDrawArrays(GL_TRIANGLES, 0, 3);

	static unsigned char px[W * H * 4];
	glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
	if (glGetError() != GL_NO_ERROR) {
		fprintf(stderr, "GL error\n");
		return 1;
	}
	int lit = 0;
	for (int i = 0; i < W * H; i++)
		lit += px[i * 4] > 64 || px[i * 4 + 1] > 64 || px[i * 4 + 2] > 64;
	const unsigned char *c = px + (H / 2 * W + W / 2) * 4;
	printf("rendered %dx%d: %d pixels inside the triangle (%.0f %%), centre RGB %u,%u,%u\n", W, H, lit,
	       100.0 * lit / (W * H), c[0], c[1], c[2]);

	if (argc > 1) {  /* a PPM to look at; GL's rows are bottom-up */
		FILE *f = fopen(argv[1], "wb");
		if (f) {
			fprintf(f, "P6\n%d %d\n255\n", W, H);
			for (int y = H - 1; y >= 0; y--)
				for (int x = 0; x < W; x++)
					fwrite(px + (y * W + x) * 4, 1, 3, f);
			fclose(f);
			printf("wrote %s\n", argv[1]);
		}
	}
	eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	eglDestroyContext(dpy, ctx);
	eglTerminate(dpy);
	return lit > W * H / 5 ? 0 : 1;  /* the triangle covers about 32 % */
}
