#ifndef PURR_VAAPI_DECODE_H
#define PURR_VAAPI_DECODE_H

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <stdint.h>

// Decode tier actually active:
//  0 = VA-API DRM PRIME 2 DMA-BUF zero-copy EGLImage (NV12)
//  1 = Software libavcodec YUV420P/NV12 texture upload fallback
typedef struct PurrVideo PurrVideo;

PurrVideo *purr_video_open(const char *path, int prefer_hw, EGLDisplay egl_dpy, int *out_tier, int *out_w, int *out_h, double *out_fps);
int purr_video_next_frame(PurrVideo *v, EGLDisplay egl_dpy, GLuint tex_y, GLuint tex_u, GLuint tex_v_or_uv, int *out_is_nv12);
void purr_video_close(PurrVideo *v, EGLDisplay egl_dpy);

#endif
