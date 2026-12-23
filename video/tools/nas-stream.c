/* nas-stream: raw NV12 frames from one TCP connection straight into the buffers of the hardware H.264 encoder.
 * nas-stream <listen ip> <port> <allowed peer ip> <w> <h> <fps> <kbit/s, or -QP for constant quality> <gop> <out.h264> */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#define N 6
static int v, out; static void *op[N], *cp[N]; static unsigned ol[N], cl[N]; static unsigned long frames_out; static long long bytes_out;
static void die(const char *s) { perror(s); exit(1); }
static void io(unsigned long r, void *a, const char *s) { int x; while ((x = ioctl(v, r, a)) < 0 && errno == EINTR); if (x < 0) die(s); }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void ctl(unsigned id, int val, const char *n) { struct v4l2_control c = { id, val }; if (ioctl(v, VIDIOC_S_CTRL, &c) < 0) fprintf(stderr, "ctrl %s: %s\n", n, strerror(errno)); }
static int bufs(int type, void **p, unsigned *l)
{
	struct v4l2_requestbuffers r = { .count = N, .type = type, .memory = V4L2_MEMORY_MMAP };
	io(VIDIOC_REQBUFS, &r, "REQBUFS"); if (r.count > N) r.count = N;
	for (unsigned i = 0; i < r.count; i++) {
		struct v4l2_buffer b = { .index = i, .type = type, .memory = V4L2_MEMORY_MMAP };
		io(VIDIOC_QUERYBUF, &b, "QUERYBUF"); l[i] = b.length;
		p[i] = mmap(0, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, v, b.m.offset); if (p[i] == MAP_FAILED) die("mmap");
	}
	return r.count;
}
static void *reader(void *a)
{
	(void)a;
	for (;;) {
		struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP };
		struct pollfd p = { v, POLLIN, 0 };
		if (poll(&p, 1, 10000) <= 0) { fprintf(stderr, "encoder timeout\n"); exit(1); }
		if (ioctl(v, VIDIOC_DQBUF, &b) < 0) { if (errno == EAGAIN) { usleep(500); continue; } if (errno == EPIPE) return 0; die("DQBUF cap"); }
		if (b.flags & V4L2_BUF_FLAG_ERROR) fprintf(stderr, "bad frame %lu\n", frames_out);
		for (unsigned o = 0; o < b.bytesused;) { ssize_t n = write(out, (char *)cp[b.index] + o, b.bytesused - o); if (n <= 0) die("write"); o += n; }
		if (b.bytesused) { frames_out++; bytes_out += b.bytesused; }
		if (b.flags & V4L2_BUF_FLAG_LAST) return 0;
		b.bytesused = 0; io(VIDIOC_QBUF, &b, "QBUF cap");
	}
}
int main(int c, char **a)
{
	if (c != 10) return fprintf(stderr, "bad arguments\n"), 2;
	int w = atoi(a[4]), h = atoi(a[5]), fps = atoi(a[6]), q = atoi(a[7]), one = 1, big = 4 << 20; unsigned fs = w * h * 3 / 2;
	v = open("/dev/video0", O_RDWR | O_NONBLOCK); if (v < 0) die("video0");
	out = open(a[9], O_WRONLY | O_CREAT | O_TRUNC, 0644); if (out < 0) die(a[9]);
	struct v4l2_format f = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE };
	f.fmt.pix.width = w; f.fmt.pix.height = h; f.fmt.pix.pixelformat = V4L2_PIX_FMT_H264; f.fmt.pix.sizeimage = 2 << 20; io(VIDIOC_S_FMT, &f, "S_FMT cap");
	f = (struct v4l2_format){ .type = V4L2_BUF_TYPE_VIDEO_OUTPUT };
	f.fmt.pix.width = w; f.fmt.pix.height = h; f.fmt.pix.pixelformat = V4L2_PIX_FMT_NV12; f.fmt.pix.colorspace = V4L2_COLORSPACE_REC709; io(VIDIOC_S_FMT, &f, "S_FMT out");
	unsigned bpl = f.fmt.pix.bytesperline, H = f.fmt.pix.height; printf("format %ux%u bpl %u size %u\n", f.fmt.pix.width, H, bpl, f.fmt.pix.sizeimage);
	if (bpl != (unsigned)w || f.fmt.pix.sizeimage < fs) return fprintf(stderr, "unsupported size\n"), 1;
	struct v4l2_streamparm s = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT }; s.parm.output.timeperframe.numerator = 1; s.parm.output.timeperframe.denominator = fps; io(VIDIOC_S_PARM, &s, "S_PARM");
	ctl(V4L2_CID_MPEG_VIDEO_GOP_SIZE, atoi(a[8]), "gop");
	if (q < 0) { ctl(V4L2_CID_MPEG_VIDEO_FRAME_RC_ENABLE, 0, "rc"); ctl(V4L2_CID_MPEG_VIDEO_BITRATE, 0, "bitrate"); ctl(V4L2_CID_MPEG_VIDEO_H264_I_FRAME_QP, -q, "iqp"); ctl(V4L2_CID_MPEG_VIDEO_H264_P_FRAME_QP, -q, "pqp"); }
	else ctl(V4L2_CID_MPEG_VIDEO_BITRATE, q * 1000, "bitrate");
	int no = bufs(V4L2_BUF_TYPE_VIDEO_OUTPUT, op, ol), nc = bufs(V4L2_BUF_TYPE_VIDEO_CAPTURE, cp, cl), t;
	for (int i = 0; i < nc; i++) { struct v4l2_buffer b = { .index = i, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP }; io(VIDIOC_QBUF, &b, "QBUF cap0"); }
	int l = socket(AF_INET, SOCK_STREAM, 0); setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one); setsockopt(l, SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
	struct sockaddr_in ad = { .sin_family = AF_INET, .sin_port = htons(atoi(a[2])) }, pe; socklen_t pl = sizeof pe; inet_pton(AF_INET, a[1], &ad.sin_addr);
	if (bind(l, (void *)&ad, sizeof ad) || listen(l, 1)) die("listen");
	printf("ready\n"); fflush(stdout); struct pollfd pp = { l, POLLIN, 0 }; if (poll(&pp, 1, 40000) <= 0) return fprintf(stderr, "nobody connected\n"), 1;
	int k = accept(l, (void *)&pe, &pl); if (k < 0) die("accept"); if (strcmp(inet_ntoa(pe.sin_addr), a[3])) return fprintf(stderr, "refused %s\n", inet_ntoa(pe.sin_addr)), 1;
	t = V4L2_BUF_TYPE_VIDEO_OUTPUT; io(VIDIOC_STREAMON, &t, "on out"); t = V4L2_BUF_TYPE_VIDEO_CAPTURE; io(VIDIOC_STREAMON, &t, "on cap");
	pthread_t th; pthread_create(&th, 0, reader, 0);
	double t0 = 0, net = 0, wait = 0; unsigned long n = 0;
	for (;;) {
		int i; double x = now();
		if (n < (unsigned)no) i = n;
		else for (;;) {
			struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT, .memory = V4L2_MEMORY_MMAP }; struct pollfd p = { v, POLLOUT, 0 };
			if (poll(&p, 1, 10000) <= 0) return fprintf(stderr, "encoder stuck\n"), 1;
			if (!ioctl(v, VIDIOC_DQBUF, &b)) { i = b.index; break; } if (errno != EAGAIN) die("DQBUF out"); usleep(300);
		}
		double y = now(); wait += y - x; unsigned g = 0;
		while (g < fs) { ssize_t r = recv(k, (char *)op[i] + g, fs - g, MSG_WAITALL); if (r <= 0) break; g += r; if (!t0) t0 = now(); }
		net += now() - y; if (g < fs) { if (g) fprintf(stderr, "cut frame: %u bytes dropped\n", g); break; }
		struct v4l2_buffer b = { .index = i, .type = V4L2_BUF_TYPE_VIDEO_OUTPUT, .memory = V4L2_MEMORY_MMAP, .bytesused = f.fmt.pix.sizeimage, .field = V4L2_FIELD_NONE, .timestamp = { n / fps, n % fps * 1000000 / fps } };
		io(VIDIOC_QBUF, &b, "QBUF out"); n++;
	}
	struct v4l2_encoder_cmd e = { .cmd = V4L2_ENC_CMD_STOP }; io(VIDIOC_ENCODER_CMD, &e, "STOP"); pthread_join(th, 0);
	double d = now() - t0; struct rusage u; getrusage(RUSAGE_SELF, &u);
	printf("in %lu out %lu frames, %.2f s = %.1f frames/s, waiting for network %.2f s, for encoder %.2f s, %.0f kbit/s, CPU user %.2f sys %.2f s\n", n, frames_out, d, n / d, net, wait, bytes_out * 8.0 * fps / (n ? n : 1) / 1000, u.ru_utime.tv_sec + u.ru_utime.tv_usec / 1e6, u.ru_stime.tv_sec + u.ru_stime.tv_usec / 1e6);
	return n != frames_out;
}
