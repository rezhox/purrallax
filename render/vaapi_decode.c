#include "vaapi_decode.h"

#include <GLES2/gl2ext.h>
#include <libdrm/drm_fourcc.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vaapi.h>
#include <libavutil/pixfmt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <va/va.h>
#include <va/va_drmcommon.h>

#ifndef GL_TEXTURE_EXTERNAL_OES
#define GL_TEXTURE_EXTERNAL_OES 0x8D65
#endif

struct PurrVideo {
    AVFormatContext *fmt;
    AVCodecContext *dec;
    AVBufferRef *hw_dev;
    AVPacket *pkt;
    AVFrame *frame;
    int stream_idx;
    int hw_active;
    int width;
    int height;
    double fps;
    PFNEGLCREATEIMAGEKHRPROC eglCreateImageKHR;
    PFNEGLDESTROYIMAGEKHRPROC eglDestroyImageKHR;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC glEGLImageTargetTexture2DOES;
    EGLImageKHR img_y;
    EGLImageKHR img_uv;
    int dmabuf_fds[4];
    int num_fds;
};

static enum AVPixelFormat g_hw_pix_fmt = AV_PIX_FMT_NONE;

static enum AVPixelFormat get_vaapi_format(AVCodecContext *ctx, const enum AVPixelFormat *pix_fmts) {
    (void)ctx;
    for (const enum AVPixelFormat *p = pix_fmts; *p != AV_PIX_FMT_NONE; p++) {
        if (*p == g_hw_pix_fmt) return *p;
    }
    return AV_PIX_FMT_NONE;
}

static void release_egl_images(PurrVideo *v, EGLDisplay egl_dpy) {
    if (v->img_y != EGL_NO_IMAGE_KHR && v->eglDestroyImageKHR) {
        v->eglDestroyImageKHR(egl_dpy, v->img_y);
        v->img_y = EGL_NO_IMAGE_KHR;
    }
    if (v->img_uv != EGL_NO_IMAGE_KHR && v->eglDestroyImageKHR) {
        v->eglDestroyImageKHR(egl_dpy, v->img_uv);
        v->img_uv = EGL_NO_IMAGE_KHR;
    }
    for (int i = 0; i < v->num_fds; i++) {
        if (v->dmabuf_fds[i] >= 0) {
            close(v->dmabuf_fds[i]);
            v->dmabuf_fds[i] = -1;
        }
    }
    v->num_fds = 0;
}

PurrVideo *purr_video_open(
    const char *path,
    int prefer_hw,
    EGLDisplay egl_dpy,
    int *out_tier,
    int *out_w,
    int *out_h,
    double *out_fps
) {
    if (!path || path[0] == '\0') return NULL;

    PurrVideo *v = (PurrVideo *)calloc(1, sizeof(PurrVideo));
    if (!v) return NULL;
    v->stream_idx = -1;
    v->img_y = EGL_NO_IMAGE_KHR;
    v->img_uv = EGL_NO_IMAGE_KHR;
    for (int i = 0; i < 4; i++) v->dmabuf_fds[i] = -1;

    if (avformat_open_input(&v->fmt, path, NULL, NULL) < 0) {
        purr_video_close(v, egl_dpy);
        return NULL;
    }
    if (avformat_find_stream_info(v->fmt, NULL) < 0) {
        purr_video_close(v, egl_dpy);
        return NULL;
    }

    const AVCodec *codec = NULL;
    v->stream_idx = av_find_best_stream(v->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (v->stream_idx < 0 || !codec) {
        purr_video_close(v, egl_dpy);
        return NULL;
    }

    AVStream *st = v->fmt->streams[v->stream_idx];
    v->dec = avcodec_alloc_context3(codec);
    if (!v->dec) {
        purr_video_close(v, egl_dpy);
        return NULL;
    }
    if (avcodec_parameters_to_context(v->dec, st->codecpar) < 0) {
        purr_video_close(v, egl_dpy);
        return NULL;
    }

    v->eglCreateImageKHR = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    v->eglDestroyImageKHR = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    v->glEGLImageTargetTexture2DOES = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");

    if (prefer_hw && v->eglCreateImageKHR && v->eglDestroyImageKHR && v->glEGLImageTargetTexture2DOES) {
        for (int i = 0;; i++) {
            const AVCodecHWConfig *cfg = avcodec_get_hw_config(codec, i);
            if (!cfg) break;
            if ((cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) &&
                cfg->device_type == AV_HWDEVICE_TYPE_VAAPI) {
                g_hw_pix_fmt = cfg->pix_fmt;
                if (av_hwdevice_ctx_create(&v->hw_dev, AV_HWDEVICE_TYPE_VAAPI, "/dev/dri/renderD128", NULL, 0) >= 0) {
                    v->dec->hw_device_ctx = av_buffer_ref(v->hw_dev);
                    v->dec->get_format = get_vaapi_format;
                    v->hw_active = 1;
                }
                break;
            }
        }
    }

    if (avcodec_open2(v->dec, codec, NULL) < 0) {
        purr_video_close(v, egl_dpy);
        return NULL;
    }

    v->pkt = av_packet_alloc();
    v->frame = av_frame_alloc();
    if (!v->pkt || !v->frame) {
        purr_video_close(v, egl_dpy);
        return NULL;
    }

    v->width = v->dec->width;
    v->height = v->dec->height;
    AVRational fr = st->avg_frame_rate;
    v->fps = (fr.num > 0 && fr.den > 0) ? ((double)fr.num / (double)fr.den) : 30.0;
    if (v->fps < 1.0 || v->fps > 240.0) v->fps = 30.0;

    if (out_tier) *out_tier = v->hw_active ? 0 : 1;
    if (out_w) *out_w = v->width;
    if (out_h) *out_h = v->height;
    if (out_fps) *out_fps = v->fps;
    return v;
}

static int upload_vaapi_dmabuf(PurrVideo *v, EGLDisplay egl_dpy, GLuint tex_y, GLuint tex_uv) {
    AVHWDeviceContext *hwctx = (AVHWDeviceContext *)v->hw_dev->data;
    AVVAAPIDeviceContext *vactx = (AVVAAPIDeviceContext *)hwctx->hwctx;
    VASurfaceID surf_id = (VASurfaceID)(uintptr_t)v->frame->data[3];

    VADRMPRIMESurfaceDescriptor desc;
    memset(&desc, 0, sizeof(desc));
    VAStatus st = vaExportSurfaceHandle(
        vactx->display,
        surf_id,
        VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
        VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS,
        &desc
    );
    if (st != VA_STATUS_SUCCESS || desc.num_layers < 2) {
        for (uint32_t i = 0; i < desc.num_objects && i < 4; i++) {
            if (desc.objects[i].fd >= 0) close(desc.objects[i].fd);
        }
        return -1;
    }

    release_egl_images(v, egl_dpy);
    v->num_fds = (int)(desc.num_objects < 4 ? desc.num_objects : 4);
    for (int i = 0; i < v->num_fds; i++) {
        v->dmabuf_fds[i] = desc.objects[i].fd;
    }

    uint32_t o0 = desc.layers[0].object_index[0];
    uint32_t o1 = desc.layers[1].object_index[0];

    EGLAttrib y_attrs[] = {
        EGL_WIDTH, (EGLAttrib)v->frame->width,
        EGL_HEIGHT, (EGLAttrib)v->frame->height,
        EGL_LINUX_DRM_FOURCC_EXT, (EGLAttrib)DRM_FORMAT_R8,
        EGL_DMA_BUF_PLANE0_FD_EXT, (EGLAttrib)desc.objects[o0].fd,
        EGL_DMA_BUF_PLANE0_OFFSET_EXT, (EGLAttrib)desc.layers[0].offset[0],
        EGL_DMA_BUF_PLANE0_PITCH_EXT, (EGLAttrib)desc.layers[0].pitch[0],
        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, (EGLAttrib)(desc.objects[o0].drm_format_modifier & 0xffffffffu),
        EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, (EGLAttrib)(desc.objects[o0].drm_format_modifier >> 32),
        EGL_NONE
    };
    EGLAttrib uv_attrs[] = {
        EGL_WIDTH, (EGLAttrib)(v->frame->width / 2),
        EGL_HEIGHT, (EGLAttrib)(v->frame->height / 2),
        EGL_LINUX_DRM_FOURCC_EXT, (EGLAttrib)DRM_FORMAT_GR88,
        EGL_DMA_BUF_PLANE0_FD_EXT, (EGLAttrib)desc.objects[o1].fd,
        EGL_DMA_BUF_PLANE0_OFFSET_EXT, (EGLAttrib)desc.layers[1].offset[0],
        EGL_DMA_BUF_PLANE0_PITCH_EXT, (EGLAttrib)desc.layers[1].pitch[0],
        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, (EGLAttrib)(desc.objects[o1].drm_format_modifier & 0xffffffffu),
        EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, (EGLAttrib)(desc.objects[o1].drm_format_modifier >> 32),
        EGL_NONE
    };

    // EGL_KHR_image_base expects EGLint[] when calling eglCreateImageKHR.
    EGLint y_int_attrs[] = {
        EGL_WIDTH, v->frame->width,
        EGL_HEIGHT, v->frame->height,
        EGL_LINUX_DRM_FOURCC_EXT, DRM_FORMAT_R8,
        EGL_DMA_BUF_PLANE0_FD_EXT, desc.objects[o0].fd,
        EGL_DMA_BUF_PLANE0_OFFSET_EXT, (EGLint)desc.layers[0].offset[0],
        EGL_DMA_BUF_PLANE0_PITCH_EXT, (EGLint)desc.layers[0].pitch[0],
        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, (EGLint)(desc.objects[o0].drm_format_modifier & 0xffffffffu),
        EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, (EGLint)(desc.objects[o0].drm_format_modifier >> 32),
        EGL_NONE
    };
    EGLint uv_int_attrs[] = {
        EGL_WIDTH, v->frame->width / 2,
        EGL_HEIGHT, v->frame->height / 2,
        EGL_LINUX_DRM_FOURCC_EXT, DRM_FORMAT_GR88,
        EGL_DMA_BUF_PLANE0_FD_EXT, desc.objects[o1].fd,
        EGL_DMA_BUF_PLANE0_OFFSET_EXT, (EGLint)desc.layers[1].offset[0],
        EGL_DMA_BUF_PLANE0_PITCH_EXT, (EGLint)desc.layers[1].pitch[0],
        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, (EGLint)(desc.objects[o1].drm_format_modifier & 0xffffffffu),
        EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, (EGLint)(desc.objects[o1].drm_format_modifier >> 32),
        EGL_NONE
    };
    (void)y_attrs;
    (void)uv_attrs;

    v->img_y = v->eglCreateImageKHR(egl_dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, y_int_attrs);
    v->img_uv = v->eglCreateImageKHR(egl_dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, uv_int_attrs);
    if (v->img_y == EGL_NO_IMAGE_KHR || v->img_uv == EGL_NO_IMAGE_KHR) {
        release_egl_images(v, egl_dpy);
        return -2;
    }

    glBindTexture(GL_TEXTURE_2D, tex_y);
    v->glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, v->img_y);
    glBindTexture(GL_TEXTURE_2D, tex_uv);
    v->glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, v->img_uv);
    return 0;
}

static int upload_sw_plane(GLuint tex, GLint internal_fmt, GLenum fmt, int w, int h, const uint8_t *data, int linesize) {
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, linesize / (fmt == GL_RG ? 2 : 1));
    glTexImage2D(GL_TEXTURE_2D, 0, internal_fmt, w, h, 0, fmt, GL_UNSIGNED_BYTE, data);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    return 0;
}

int purr_video_next_frame(PurrVideo *v, EGLDisplay egl_dpy, GLuint tex_y, GLuint tex_u, GLuint tex_v_or_uv, int *out_is_nv12) {
    if (!v) return -1;

    for (int tries = 0; tries < 256; tries++) {
        int r = avcodec_receive_frame(v->dec, v->frame);
        if (r == 0) {
            if (v->hw_active && v->frame->format == AV_PIX_FMT_VAAPI) {
                if (upload_vaapi_dmabuf(v, egl_dpy, tex_y, tex_v_or_uv) == 0) {
                    if (out_is_nv12) *out_is_nv12 = 1;
                    av_frame_unref(v->frame);
                    return 0;
                }
                av_frame_unref(v->frame);
                return -3; // caller can reopen in SW fallback tier
            } else if (v->frame->format == AV_PIX_FMT_NV12) {
                upload_sw_plane(tex_y, GL_R8, GL_RED, v->frame->width, v->frame->height, v->frame->data[0], v->frame->linesize[0]);
                upload_sw_plane(tex_v_or_uv, GL_RG8, GL_RG, v->frame->width / 2, v->frame->height / 2, v->frame->data[1], v->frame->linesize[1]);
                if (out_is_nv12) *out_is_nv12 = 1;
                av_frame_unref(v->frame);
                return 0;
            } else if (v->frame->format == AV_PIX_FMT_YUV420P) {
                upload_sw_plane(tex_y, GL_R8, GL_RED, v->frame->width, v->frame->height, v->frame->data[0], v->frame->linesize[0]);
                upload_sw_plane(tex_u, GL_R8, GL_RED, v->frame->width / 2, v->frame->height / 2, v->frame->data[1], v->frame->linesize[1]);
                upload_sw_plane(tex_v_or_uv, GL_R8, GL_RED, v->frame->width / 2, v->frame->height / 2, v->frame->data[2], v->frame->linesize[2]);
                if (out_is_nv12) *out_is_nv12 = 0;
                av_frame_unref(v->frame);
                return 0;
            }
            av_frame_unref(v->frame);
            continue;
        }
        if (r == AVERROR_EOF) {
            av_seek_frame(v->fmt, v->stream_idx, 0, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(v->dec);
            continue;
        }

        int rr = av_read_frame(v->fmt, v->pkt);
        if (rr < 0) {
            // Loop cleanly at EOF.
            av_seek_frame(v->fmt, v->stream_idx, 0, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(v->dec);
            continue;
        }
        if (v->pkt->stream_index == v->stream_idx) {
            avcodec_send_packet(v->dec, v->pkt);
        }
        av_packet_unref(v->pkt);
    }
    return -2;
}

void purr_video_close(PurrVideo *v, EGLDisplay egl_dpy) {
    if (!v) return;
    release_egl_images(v, egl_dpy);
    if (v->frame) av_frame_free(&v->frame);
    if (v->pkt) av_packet_free(&v->pkt);
    if (v->dec) avcodec_free_context(&v->dec);
    if (v->hw_dev) av_buffer_unref(&v->hw_dev);
    if (v->fmt) avformat_close_input(&v->fmt);
    free(v);
}
