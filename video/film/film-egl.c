/* libEGL.so.1 for Chromium on this NAS. It passes every call on to the system library and adds one thing: when the page
 * asks for it, the finished picture goes from the GPU straight into the buffers of the hardware H.264 encoder.
 *
 * Chromium keeps the finished picture in one texture. A screenshot would copy it to the CPU three times and compress it,
 * about 350 ms for a Full HD frame. Here the GPU itself converts it to NV12, writing into the encoder's memory (dma-buf).
 *
 * The page gives the orders through a small WebGL canvas, because its calls run in the right thread and in the right order:
 *   readPixels of 3x5 pixels: encode the picture that is on the screen now;   5x3: finish the file
 * Environment: FILM_OUT file.h264, FILM_W, FILM_H, FILM_FPS, FILM_Q (-QP or kbit/s), FILM_GOP. Without FILM_OUT it only passes calls on.
 * A picture that is taller than wide is encoded turned by 90 degrees: the encoder takes at most 1088 lines.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
typedef void *P; typedef unsigned U; typedef int I; typedef unsigned long long T64;
#define N 4

static P sys; static P (*gpa)(const char *);
static const char *out_path; static int W, H, EW, EH, fps, q, gop, turned;
static void die(const char *f, ...) { va_list a; va_start(a, f); fprintf(stderr, "film-egl: "); vfprintf(stderr, f, a); fprintf(stderr, " (%s)\n", strerror(errno)); va_end(a); _exit(41); }
static int env(const char *n, int d) { const char *s = getenv(n); return s ? atoi(s) : d; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
__attribute__((constructor)) static void start(void)
{
	sys = dlopen("/usr/lib/aarch64-linux-gnu/libEGL.so.1", RTLD_NOW | RTLD_LOCAL); if (!sys) die("%s", dlerror());
	gpa = dlsym(sys, "eglGetProcAddress"); out_path = getenv("FILM_OUT");
	W = env("FILM_W", 1920); H = env("FILM_H", 1080); fps = env("FILM_FPS", 30); q = env("FILM_Q", -20); gop = env("FILM_GOP", 60);
	turned = H > W; EW = turned ? H : W; EH = turned ? W : H;
}

/* ---- encoder ---- */
static int v = -1, out; static FILE *index_file; static P cp[N + 2]; static int dfd[N], no; static unsigned size, bpl, lines; static unsigned long taken, written;
static double waited, t0; static pthread_t tc, tk;
static void io(unsigned long r, void *a, const char *s) { int x; while ((x = ioctl(v, r, a)) < 0 && errno == EINTR); if (x < 0) die("%s", s); }
static void ctl(unsigned id, int val) { struct v4l2_control c = { id, val }; if (ioctl(v, VIDIOC_S_CTRL, &c) < 0) die("control %x", id); }
static void *collect(void *a)
{
	for (;;) {
		struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP }; struct pollfd p = { v, POLLIN, 0 };
		poll(&p, 1, 1000);
		if (ioctl(v, VIDIOC_DQBUF, &b) < 0) { if (errno == EAGAIN) { usleep(500); continue; } if (errno == EPIPE) return a; die("DQBUF capture"); }
		if (b.flags & V4L2_BUF_FLAG_ERROR) die("encoder error in frame %lu", written);
		for (unsigned o = 0; o < b.bytesused;) { ssize_t n = write(out, (char *)cp[b.index] + o, b.bytesused - o); if (n <= 0) die("write"); o += n; }
		if (b.bytesused) { written++; fprintf(index_file, "%u %d\n", b.bytesused, !!(b.flags & V4L2_BUF_FLAG_KEYFRAME)); }
		if (b.flags & V4L2_BUF_FLAG_LAST) return a;
		b.bytesused = 0; io(VIDIOC_QBUF, &b, "QBUF capture");
	}
}
static void open_encoder(void)
{
	v = open("/dev/video0", O_RDWR | O_NONBLOCK); if (v < 0) die("/dev/video0"); out = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644); if (out < 0) die("%s", out_path);
	char s[4096]; snprintf(s, sizeof s, "%s.index", out_path); index_file = fopen(s, "w"); if (!index_file) die("%s", s);	/* size of every frame, for the MP4 index */
	struct v4l2_format f = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE };
	f.fmt.pix.width = EW; f.fmt.pix.height = EH; f.fmt.pix.pixelformat = V4L2_PIX_FMT_H264; f.fmt.pix.sizeimage = 2 << 20; io(VIDIOC_S_FMT, &f, "S_FMT capture");
	f = (struct v4l2_format){ .type = V4L2_BUF_TYPE_VIDEO_OUTPUT }; f.fmt.pix.width = EW; f.fmt.pix.height = EH; f.fmt.pix.pixelformat = V4L2_PIX_FMT_NV12; f.fmt.pix.colorspace = V4L2_COLORSPACE_REC709;
	io(VIDIOC_S_FMT, &f, "S_FMT output"); bpl = f.fmt.pix.bytesperline; size = f.fmt.pix.sizeimage; lines = f.fmt.pix.height;
	if ((int)f.fmt.pix.width != EW || (int)lines != EH || bpl % 64 || lines % 2) die("the encoder does not take %dx%d (width must divide by 64)", EW, EH);
	struct v4l2_streamparm sp = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT }; sp.parm.output.timeperframe.numerator = 1; sp.parm.output.timeperframe.denominator = fps; io(VIDIOC_S_PARM, &sp, "S_PARM");
	ctl(V4L2_CID_MPEG_VIDEO_GOP_SIZE, gop);
	if (q < 0) { ctl(V4L2_CID_MPEG_VIDEO_FRAME_RC_ENABLE, 0); ctl(V4L2_CID_MPEG_VIDEO_BITRATE, 0); ctl(V4L2_CID_MPEG_VIDEO_H264_I_FRAME_QP, -q); ctl(V4L2_CID_MPEG_VIDEO_H264_P_FRAME_QP, -q); } else ctl(V4L2_CID_MPEG_VIDEO_BITRATE, q * 1000);
	struct v4l2_requestbuffers r = { .count = N, .type = V4L2_BUF_TYPE_VIDEO_OUTPUT, .memory = V4L2_MEMORY_MMAP }; io(VIDIOC_REQBUFS, &r, "REQBUFS output"); no = r.count > N ? N : r.count;
	for (int i = 0; i < no; i++) { struct v4l2_exportbuffer e = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT, .index = i, .flags = O_RDWR | O_CLOEXEC }; io(VIDIOC_EXPBUF, &e, "EXPBUF"); dfd[i] = e.fd; }
	r = (struct v4l2_requestbuffers){ .count = N + 2, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP }; io(VIDIOC_REQBUFS, &r, "REQBUFS capture");
	for (unsigned i = 0; i < r.count && i < N + 2; i++) {
		struct v4l2_buffer b = { .index = i, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP }; io(VIDIOC_QUERYBUF, &b, "QUERYBUF");
		cp[i] = mmap(0, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, v, b.m.offset); if (cp[i] == MAP_FAILED) die("mmap"); io(VIDIOC_QBUF, &b, "QBUF capture");
	}
	int t = V4L2_BUF_TYPE_VIDEO_OUTPUT; io(VIDIOC_STREAMON, &t, "STREAMON output"); t = V4L2_BUF_TYPE_VIDEO_CAPTURE; io(VIDIOC_STREAMON, &t, "STREAMON capture");
}
static int free_buffer(void)
{
	if (taken < (unsigned long)no) return taken;
	double a = now();
	for (;;) {
		struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT, .memory = V4L2_MEMORY_MMAP };
		if (!ioctl(v, VIDIOC_DQBUF, &b)) { waited += now() - a; return b.index; }
		if (errno != EAGAIN) die("DQBUF output"); if (now() - a > 15) die("the encoder is stuck"); usleep(500);
	}
}

/* ---- picture -> encoder buffer, in a context of our own, so that Chromium's drawing state stays as it is ---- */
static P dpy, mctx, chr; static U prog, sampler, fbo[N], vao; static int ready; static P (*mkctx)(P, P, P, const I *);
#define G(ret, n, a) static ret (*n) a
G(U, eMakeCurrent, (P, P, P, P)); G(P, eCurrentCtx, (void)); G(P, eCurrentSurf, (I)); G(P, eCreateImage, (P, P, U, P, const I *)); G(P, eCreateSync, (P, U, const I *)); G(U, eWaitSync, (P, P, I, T64)); G(U, eDestroySync, (P, P)); G(I, eError, (void));
G(void, gReadPixels, (I, I, I, I, U, U, P)); G(void, gFlush, (void)); G(void, gGetIntegerv, (U, I *)); G(void, gFbParam, (U, U, U, I *)); G(U, gCreateProgram, (void)); G(U, gCreateShader, (U)); G(void, gShaderSource, (U, I, const char **, I *)); G(void, gCompile, (U)); G(void, gAttach, (U, U)); G(void, gLink, (U)); G(void, gGetProgramiv, (U, U, I *));
G(void, gUse, (U)); G(void, gGenTex, (I, U *)); G(void, gBindTex, (U, U)); G(void, gImageTarget, (U, P)); G(void, gGenFb, (I, U *)); G(void, gBindFb, (U, U)); G(void, gFbTex, (U, U, U, U, I)); G(U, gFbStatus, (U)); G(void, gViewport, (I, I, I, I)); G(void, gDraw, (U, I, I)); G(void, gGenSamplers, (I, U *)); G(void, gBindSampler, (U, U)); G(void, gSamplerI, (U, U, I)); G(void, gGenVao, (I, U *)); G(void, gBindVao, (U)); G(U, gError, (void)); G(void, gInvalidate, (U, I, const U *));
static P find_function(const char *n) { P p = gpa(n); if (!p) p = dlsym(sys, n); if (!p) die("no function %s", n); return p; }
static void load_functions(void)
{
#define F(z, n) *(P *)&z = find_function(n)
	F(eMakeCurrent, "eglMakeCurrent"); F(eCurrentCtx, "eglGetCurrentContext"); F(eCurrentSurf, "eglGetCurrentSurface"); F(eCreateImage, "eglCreateImageKHR"); F(eCreateSync, "eglCreateSyncKHR"); F(eWaitSync, "eglClientWaitSyncKHR"); F(eDestroySync, "eglDestroySyncKHR"); F(eError, "eglGetError");
	F(gCreateProgram, "glCreateProgram"); F(gCreateShader, "glCreateShader"); F(gShaderSource, "glShaderSource"); F(gCompile, "glCompileShader"); F(gAttach, "glAttachShader"); F(gLink, "glLinkProgram"); F(gGetProgramiv, "glGetProgramiv"); F(gUse, "glUseProgram"); F(gGenTex, "glGenTextures"); F(gBindTex, "glBindTexture"); F(gImageTarget, "glEGLImageTargetTexture2DOES"); F(gGenFb, "glGenFramebuffers"); F(gBindFb, "glBindFramebuffer"); F(gFbTex, "glFramebufferTexture2D"); F(gFbStatus, "glCheckFramebufferStatus"); F(gViewport, "glViewport"); F(gDraw, "glDrawArrays"); F(gGenSamplers, "glGenSamplers"); F(gBindSampler, "glBindSampler"); F(gSamplerI, "glSamplerParameteri"); F(gGenVao, "glGenVertexArrays"); F(gBindVao, "glBindVertexArray"); F(gError, "glGetError"); F(gFlush, "glFlush"); F(gGetIntegerv, "glGetIntegerv"); F(gFbParam, "glGetFramebufferAttachmentParameteriv"); F(gInvalidate, "glInvalidateFramebuffer");
}
static void shader(U typ, const char *s) { U x = gCreateShader(typ); gShaderSource(x, 1, &s, 0); gCompile(x); gAttach(prog, x); }
static void prepare(void)
{
	open_encoder(); prog = gCreateProgram(); shader(0x8B31, "#version 300 es\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.0-1.0,0,1);}");
	/* the target is an RGBA texture a quarter as wide: one pixel holds four luma samples or two chroma pairs. BT.709, limited range */
	char s[2000]; snprintf(s, sizeof s, "#version 300 es\nprecision highp float;precision highp int;uniform highp sampler2D s;out vec4 o;const vec2 E=vec2(%d,%d);"
		"vec3 g(vec2 p){p/=E;return texture(s,%s).rgb;}float Y(float x,float y){return dot(g(vec2(x,y)),vec3(.18259,.61423,.06201))+.062745;}"
		"void main(){vec2 p=floor(gl_FragCoord.xy);if(p.y<E.y){float x=p.x*4.0+.5,y=p.y+.5;o=vec4(Y(x,y),Y(x+1.0,y),Y(x+2.0,y),Y(x+3.0,y));}else{float x=p.x*4.0+1.0,y=(p.y-E.y)*2.0+1.0;vec3 a=g(vec2(x,y)),b=g(vec2(x+2.0,y)),U=vec3(-.10064,-.33857,.43922),V=vec3(.43922,-.39894,-.04027);o=vec4(dot(a,U),dot(a,V),dot(b,U),dot(b,V))+.501961;}}", EW, EH, turned ? "vec2(1.0-p.y,p.x)" : "p");
	shader(0x8B30, s); gLink(prog); I ok; gGetProgramiv(prog, 0x8B82, &ok); if (!ok) die("shader");
	gGenSamplers(1, &sampler); gSamplerI(sampler, 0x2801, 0x2601); gSamplerI(sampler, 0x2800, 0x2601); gSamplerI(sampler, 0x2802, 0x812F); gSamplerI(sampler, 0x2803, 0x812F); gGenVao(1, &vao); gGenFb(no, fbo);
	for (int i = 0; i < no; i++) {
		I a[] = { 0x3057, EW / 4, 0x3056, EH * 3 / 2, 0x3271, 0x34324241 /* ABGR8888 */, 0x3272, dfd[i], 0x3273, 0, 0x3274, bpl, 0x3038 }; U t;
		P im = eCreateImage(dpy, 0, 0x3270, 0, a); if (!im) die("dma-buf import %x", eError());
		gGenTex(1, &t); gBindTex(0xDE1, t); gImageTarget(0xDE1, im); gBindFb(0x8D40, fbo[i]); gFbTex(0x8D40, 0x8CE0, 0xDE1, t, 0); if (gFbStatus(0x8D40) != 0x8CD5) die("framebuffer on the encoder's memory %x", gError());
	}
	ready = 1; t0 = now();
}
static struct { int i; P s; } queue[N + 1]; static unsigned long kw, kr; static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t cd = PTHREAD_COND_INITIALIZER; static int finished;
static void *feed_encoder(void *a)	/* waits until the GPU has finished a picture, then gives it to the encoder */
{
	for (;;) {
		pthread_mutex_lock(&mx); while (kr == kw && !finished) pthread_cond_wait(&cd, &mx); if (kr == kw) { pthread_mutex_unlock(&mx); return a; }
		int i = queue[kr % N].i; P s = queue[kr % N].s; pthread_mutex_unlock(&mx);
		if (eWaitSync(dpy, s, 0, 10000000000ULL) != 0x30F6) die("the GPU did not finish frame %lu", kr); eDestroySync(dpy, s);
		struct v4l2_buffer b = { .index = i, .type = V4L2_BUF_TYPE_VIDEO_OUTPUT, .memory = V4L2_MEMORY_MMAP, .bytesused = size, .field = V4L2_FIELD_NONE, .timestamp = { kr / fps, kr % fps * 1000000 / fps } };
		io(VIDIOC_QBUF, &b, "QBUF output"); pthread_mutex_lock(&mx); kr++; pthread_mutex_unlock(&mx);
	}
}
static U live[64], picture; static int nz;
/* The last thing drawn in every frame is the finished picture, so its texture is the target that is bound now. A frame
 * without changes draws nothing: then the previous texture still holds the picture. */
static void find_picture(void)
{
	I fb = 0, t = 0; gGetIntegerv(0x8CA6, &fb); if (fb) gFbParam(0x8CA9, 0x8CE0, 0x8CD1, &t);
	for (int k = 0; k < nz; k++) if (live[k] == (U)t) { picture = t; return; }
	for (int k = 0; k < nz; k++) if (live[k] == picture) return;
	if (nz == 1) { picture = live[0]; return; }	/* the first frame changed nothing, and only one texture can hold the picture */
	die("the texture with the finished picture was not found");
}
static void frame(int stop)
{
	if (!out_path) return; if (!stop) find_picture();
	P c = eCurrentCtx(), d = eCurrentSurf(0x3059), r = eCurrentSurf(0x305A);
	if (!eMakeCurrent(dpy, 0, 0, mctx)) die("eglMakeCurrent");
	if (!ready) { prepare(); pthread_create(&tc, 0, collect, 0); pthread_create(&tk, 0, feed_encoder, 0); }
	if (!stop) {
		int i = free_buffer(); U attachment = 0x8CE0; gBindFb(0x8D40, fbo[i]); gInvalidate(0x8D40, 1, &attachment); gViewport(0, 0, EW / 4, EH * 3 / 2); gUse(prog); gBindVao(vao); gBindTex(0xDE1, picture); gBindSampler(0, sampler); gDraw(4, 0, 3);
		P s = eCreateSync(dpy, 0x30F9, 0); gFlush(); U e = gError(); if (e || !s) die("GL error %x", e);
		pthread_mutex_lock(&mx); queue[kw % N].i = i; queue[kw % N].s = s; kw++; taken++; pthread_cond_signal(&cd); pthread_mutex_unlock(&mx);
	} else {
		pthread_mutex_lock(&mx); finished = 1; pthread_cond_signal(&cd); pthread_mutex_unlock(&mx); pthread_join(tk, 0);
		struct v4l2_encoder_cmd e = { .cmd = V4L2_ENC_CMD_STOP }; io(VIDIOC_ENCODER_CMD, &e, "STOP"); pthread_join(tc, 0); if (close(out) || fclose(index_file)) die("close");
		fprintf(stderr, "film-egl: %lu frames in, %lu out, %.2f s, waiting for the encoder %.2f s\n", taken, written, now() - t0, waited); if (taken != written) die("frames are missing");
		out_path = 0;
	}
	if (!eMakeCurrent(dpy, d, r, c)) die("eglMakeCurrent back");
}

/* ---- the calls that we look at ---- */
static void w_ReadPixels(I x, I y, I w, I h, U f, U t, P p)
{
	if (w == 3 && h == 5) frame(0); else if (w == 5 && h == 3) frame(1);
	gReadPixels(x, y, w, h, f, t, p);
}
/* textures that can hold the finished picture: exactly its size, RGBA */
static void (*gTexStorage)(U, I, U, I, I), (*gDelTex)(I, const U *);
static void w_TexStorage(U t, I l, U f, I w, I h)
{
	gTexStorage(t, l, f, w, h); I x = 0;
	if (out_path && f == 0x8058 && w == W && h == H && nz < 64) { gGetIntegerv(0x8069, &x); if (x) live[nz++] = x; }
}
static void w_DelTex(I n, const U *t)
{
	for (I i = 0; i < n; i++) for (int k = 0; k < nz; k++) if (live[k] == t[i]) { memmove(live + k, live + k + 1, (nz - k - 1) * sizeof *live); nz--; break; }
	gDelTex(n, t);
}
static P w_CreateContext(P d, P c, P s, const I *a)
{
	P r = mkctx(d, c, s, a); if (!r || !out_path || chr) return r;
	chr = r; dpy = d; load_functions(); mctx = mkctx(d, c, r, a); if (!mctx) die("own context %x", eError()); return r;
}
P eglGetProcAddress(const char *n)
{
	P p = gpa(n); if (!p) p = dlsym(sys, n); if (!p) return 0;
	if (!strcmp(n, "glReadPixels")) { *(P *)&gReadPixels = p; return w_ReadPixels; }
	if (!strcmp(n, "glTexStorage2DEXT") || !strcmp(n, "glTexStorage2D")) { *(P *)&gTexStorage = p; return w_TexStorage; }
	if (!strcmp(n, "glDeleteTextures")) { *(P *)&gDelTex = p; return w_DelTex; }
	if (!strcmp(n, "eglCreateContext")) { *(P *)&mkctx = p; return w_CreateContext; }
	return p;
}
#define X(n) P n(P a, P b, P c, P d, P e, P f) { static P (*r)(P, P, P, P, P, P); if (!r) r = eglGetProcAddress(#n); return r(a, b, c, d, e, f); }
X(eglBindAPI) X(eglBindTexImage) X(eglChooseConfig) X(eglClientWaitSync) X(eglCopyBuffers) X(eglCreateContext) X(eglCreateImage) X(eglCreatePbufferFromClientBuffer) X(eglCreatePbufferSurface) X(eglCreatePixmapSurface) X(eglCreatePlatformPixmapSurface) X(eglCreatePlatformWindowSurface) X(eglCreateSync) X(eglCreateWindowSurface) X(eglDestroyContext) X(eglDestroyImage) X(eglDestroySurface) X(eglDestroySync) X(eglGetConfigAttrib) X(eglGetConfigs) X(eglGetCurrentContext) X(eglGetCurrentDisplay) X(eglGetCurrentSurface) X(eglGetDisplay) X(eglGetError) X(eglGetPlatformDisplay) X(eglGetSyncAttrib) X(eglInitialize) X(eglMakeCurrent) X(eglQueryAPI) X(eglQueryContext) X(eglQueryString) X(eglQuerySurface) X(eglReleaseTexImage) X(eglReleaseThread) X(eglSurfaceAttrib) X(eglSwapBuffers) X(eglSwapInterval) X(eglTerminate) X(eglWaitClient) X(eglWaitGL) X(eglWaitNative) X(eglWaitSync)
