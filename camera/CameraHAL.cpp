/*
 * Open-source V4L2 + ION Camera HAL v1.0 for Sony Xperia Miro (mesona / msm7x27a)
 * Drives /dev/video100 (msm server), /dev/video0 (isx006 rear),
 * /dev/video2 (mt9v115 front), /dev/msm_camera/config0, and /dev/ion directly.
 *
 * Licensed under the Apache License, Version 2.0.
 */

#define LOG_TAG "CameraHAL"

#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <cutils/log.h>
#include <cutils/properties.h>
#include <utils/Mutex.h>
#include <utils/String8.h>

#include <hardware/camera.h>
#include <hardware/hardware.h>
#include <camera/Camera.h>
#include <camera/CameraParameters.h>
#include <system/graphics.h>
#include <ui/GraphicBufferMapper.h>
#include <ui/Rect.h>

extern "C" {
#include <jpeglib.h>
#include <jerror.h>
}

using namespace android;

/* ========================================================================= */
/* Kernel ABI definitions (matching kernel/sony/msm7x27a)                    */
/* ========================================================================= */

#define PAGE_ALIGN_SZ(x) (((x) + 4095u) & ~4095u)
#define ION_CAMERA_HEAP_BIT (1u << 20) /* ION_CAMERA_HEAP_ID = 20 */

struct k_ion_allocation_data {
    size_t len;
    size_t align;
    unsigned int heap_mask;
    unsigned int flags;
    void *handle;
};

struct k_ion_fd_data {
    void *handle;
    int fd;
};

struct k_ion_handle_data {
    void *handle;
};

#define K_ION_IOC_ALLOC _IOWR('I', 0, struct k_ion_allocation_data)
#define K_ION_IOC_FREE  _IOWR('I', 1, struct k_ion_handle_data)
#define K_ION_IOC_SHARE _IOWR('I', 4, struct k_ion_fd_data)

struct k_msm_isp_cmd {
    int32_t id;
    uint16_t length;
    void *value;
};

struct k_msm_vfe_cfg_cmd {
    int cmd_type;
    uint16_t length;
    void *value;
};

struct k_v4l2_event_subscription {
    uint32_t type;
    uint32_t id;
    uint32_t flags;
    uint32_t reserved[5];
};

struct k_v4l2_event {
    uint32_t type;
    union {
        uint8_t data[64];
        uint64_t align64;
    } u;
    uint32_t pending;
    uint32_t sequence;
    struct timespec timestamp;
    uint32_t id;
    uint32_t reserved[8];
};

struct k_msm_camera_v4l2_ioctl_t {
    void *ioctl_ptr;
};

struct k_plane_data {
    int plane_id;
    uint32_t offset;
    unsigned long size;
};

struct k_img_plane_info {
    uint32_t width;
    uint32_t height;
    uint32_t pixelformat;
    uint8_t buffer_type;
    uint8_t output_port;
    uint32_t ext_mode;
    uint8_t num_planes;
    struct k_plane_data plane[8];
    uint32_t sp_y_offset;
    uint8_t vpe_can_use;
};

struct k_msm_ctrl_cmd {
    uint16_t type;
    uint16_t length;
    void *value;
    uint16_t status;
    uint32_t timeout_ms;
    int resp_fd;
    int vnode_id;
    int queue_idx;
    uint32_t evt_id;
    uint32_t stream_type;
    int config_ident;
};

struct k_msm_cam_evt_msg {
    unsigned short type;
    unsigned short msg_id;
    unsigned int len;
    uint32_t frame_id;
    void *data;
    struct timespec timestamp;
};

struct k_msm_isp_event_ctrl {
    unsigned short resptype;
    union {
        struct k_msm_cam_evt_msg isp_msg;
        struct k_msm_ctrl_cmd ctrl;
        uint8_t raw[1024];
    } isp_data;
};

struct k_v4l2_control_roi {
    uint32_t id;
    int32_t value;
    uint16_t focus_roi[6];
};

struct k_flash_ctrl_data {
    int flashtype;
    int ledmode;
    union {
        int led_state;
        int raw[2];
    } ctrl_data;
};

struct k_sensor_cfg_data {
    int cfgtype;
    int mode;
    int rs;
    uint8_t max_steps;
    uint8_t pad[3];
    union {
        int8_t flash_state;
        int8_t rc_af_check;
        uint8_t raw[20];
    } cfg;
};

#ifndef V4L2_EVENT_ALL
#define V4L2_EVENT_ALL 0
#endif

#define K_VIDIOC_DQEVENT                 _IOR('V', 89, struct k_v4l2_event)
#define K_VIDIOC_SUBSCRIBE_EVENT         _IOW('V', 90, struct k_v4l2_event_subscription)
#define K_MSM_CAM_V4L2_IOCTL_CTRL_CMD_DONE     _IOWR('V', 192 + 4, struct k_msm_camera_v4l2_ioctl_t *)
#define K_MSM_CAM_V4L2_IOCTL_GET_EVENT_PAYLOAD _IOWR('V', 192 + 5, struct k_msm_camera_v4l2_ioctl_t *)

#define K_MSM_CAM_IOCTL_CONFIG_VFE          0x40046d05U
#define K_MSM_CAM_IOCTL_AXI_CONFIG          0x40046d10U
#define K_MSM_CAM_IOCTL_SENSOR_IO_CFG       0x40046d15U
#define K_MSM_CAM_IOCTL_FLASH_CTRL          0x40046d20U
#define K_MSM_CAM_IOCTL_SENSOR_V4L2_S_CTRL  0x80146d2fU
#define K_MSM_CAM_IOCTL_SET_VFE_OUTPUT_TYPE 0x40046d32U

#define K_V4L2_CID_EXPOSURE      0x00980911U
#define K_V4L2_CID_WB_TEMP       0x0098091aU
#define K_V4L2_CID_AF            0x0098092fU
#define K_V4L2_CID_AF_MODE       0x00980930U

#define K_CFG_SET_MODE           0
#define K_CFG_SENSOR_INIT        29
#define K_CFG_GET_FLASH_STATE    47
#define K_CFG_GET_RC_AF_CHECK    48

enum {
    K_LED_MODE_OFF = 0,
    K_LED_MODE_AUTO = 1,
    K_LED_MODE_ON = 2,
    K_LED_MODE_TORCH = 3,
};

enum {
    K_LED_STATE_OFF = 0,
    K_LED_STATE_LOW = 1,
    K_LED_STATE_HIGH = 2,
    K_LED_STATE_INIT = 3,
    K_LED_STATE_RELEASE = 4,
};

enum {
    K_AF_ON = 0,
    K_AF_SAF = 2,
    K_AF_CAF = 3,
    K_AF_INFINITY = 4,
    K_AF_OFF = 5,
};

/* ========================================================================= */
/* Helpers: timing, NV21 scaling, gralloc copy, libjpeg encoder              */
/* ========================================================================= */

static int64_t now_monotonic_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void scale_nv21(const uint8_t *src, int src_w, int src_h,
                       uint8_t *dst, int dst_w, int dst_h) {
    if (!src || !dst || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) return;
    if (src_w == dst_w && src_h == dst_h) {
        memcpy(dst, src, (size_t)dst_w * dst_h * 3 / 2);
        return;
    }
    uint32_t step_x = ((uint32_t)src_w << 16) / (uint32_t)dst_w;
    uint32_t step_y = ((uint32_t)src_h << 16) / (uint32_t)dst_h;
    uint32_t fy = 0;
    for (int y = 0; y < dst_h; y++, fy += step_y) {
        const uint8_t *src_row = src + (fy >> 16) * src_w;
        uint8_t *dst_row = dst + y * dst_w;
        uint32_t fx = 0;
        for (int x = 0; x < dst_w; x++, fx += step_x) {
            dst_row[x] = src_row[fx >> 16];
        }
    }
    const uint8_t *src_uv = src + src_w * src_h;
    uint8_t *dst_uv = dst + dst_w * dst_h;
    int dst_uv_h = dst_h >> 1;
    int dst_uv_w = dst_w >> 1;
    uint32_t fy_uv = 0;
    for (int y = 0; y < dst_uv_h; y++, fy_uv += step_y) {
        const uint16_t *src_uv_row = (const uint16_t *)(src_uv + (fy_uv >> 16) * src_w);
        uint16_t *dst_uv_row = (uint16_t *)(dst_uv + y * dst_w);
        uint32_t fx = 0;
        for (int x = 0; x < dst_uv_w; x++, fx += step_x) {
            dst_uv_row[x] = src_uv_row[fx >> 16];
        }
    }
}

static void mirror_nv21_horizontal(uint8_t *buf, int w, int h) {
    if (!buf || w <= 1 || h <= 0) return;
    for (int y = 0; y < h; y++) {
        uint8_t *row = buf + y * w;
        for (int x = 0; x < w / 2; x++) {
            uint8_t tmp = row[x];
            row[x] = row[w - 1 - x];
            row[w - 1 - x] = tmp;
        }
    }
    uint8_t *uv = buf + w * h;
    int uv_h = h / 2;
    int uv_w = w / 2;
    for (int y = 0; y < uv_h; y++) {
        uint16_t *row = (uint16_t *)(uv + y * w);
        for (int x = 0; x < uv_w / 2; x++) {
            uint16_t tmp = row[x];
            row[x] = row[uv_w - 1 - x];
            row[uv_w - 1 - x] = tmp;
        }
    }
}

struct mem_jpeg_dest {
    struct jpeg_destination_mgr pub;
    JOCTET *buffer;
    size_t bufsize;
    size_t *outsize;
    bool overflow;
};

static void jpeg_mem_init_dest(j_compress_ptr cinfo) {
    mem_jpeg_dest *dest = (mem_jpeg_dest *)cinfo->dest;
    dest->pub.next_output_byte = dest->buffer;
    dest->pub.free_in_buffer = dest->bufsize;
    dest->overflow = false;
}

static boolean jpeg_mem_empty_output(j_compress_ptr cinfo) {
    mem_jpeg_dest *dest = (mem_jpeg_dest *)cinfo->dest;
    dest->overflow = true;
    return FALSE;
}

static void jpeg_mem_term_dest(j_compress_ptr cinfo) {
    mem_jpeg_dest *dest = (mem_jpeg_dest *)cinfo->dest;
    *dest->outsize = dest->bufsize - dest->pub.free_in_buffer;
}

static uint8_t clamp_u8(int v) {
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (uint8_t)v;
}

static int encode_nv21_to_jpeg(const uint8_t *nv21, int width, int height,
                               int quality, int rotation_deg,
                               uint8_t **out_buf, size_t *out_sz) {
    if (!nv21 || !out_buf || !out_sz || width <= 0 || height <= 0) return -1;

    if (quality < 10) quality = 10;
    if (quality > 100) quality = 100;

    int rot = ((rotation_deg % 360) + 360) % 360;
    if (rot != 0 && rot != 90 && rot != 180 && rot != 270) rot = 0;
    int out_w = (rot == 90 || rot == 270) ? height : width;
    int out_h = (rot == 90 || rot == 270) ? width : height;

    size_t max_sz = (size_t)out_w * out_h * 3 / 2 + 65536;
    uint8_t *jpeg_buf = (uint8_t *)malloc(max_sz);
    uint8_t *rgb_row = (uint8_t *)malloc((size_t)out_w * 3);
    if (!jpeg_buf || !rgb_row) {
        free(jpeg_buf);
        free(rgb_row);
        return -1;
    }

    struct jpeg_compress_struct cinfo;
    struct jpeg_error_mgr jerr;
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_compress(&cinfo);

    mem_jpeg_dest dest;
    dest.pub.init_destination = jpeg_mem_init_dest;
    dest.pub.empty_output_buffer = jpeg_mem_empty_output;
    dest.pub.term_destination = jpeg_mem_term_dest;
    dest.buffer = (JOCTET *)jpeg_buf;
    dest.bufsize = max_sz;
    dest.outsize = out_sz;
    dest.overflow = false;
    *out_sz = 0;
    cinfo.dest = (struct jpeg_destination_mgr *)&dest;

    cinfo.image_width = out_w;
    cinfo.image_height = out_h;
    cinfo.input_components = 3;
    cinfo.in_color_space = JCS_RGB;

    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, quality, TRUE);
    jpeg_start_compress(&cinfo, TRUE);

    const uint8_t *y_plane = nv21;
    const uint8_t *vu_plane = nv21 + (size_t)width * height;
    JSAMPROW row_ptr[1] = { rgb_row };

    while (cinfo.next_scanline < cinfo.image_height) {
        int oy = (int)cinfo.next_scanline;
        for (int ox = 0; ox < out_w; ox++) {
            int sx = ox, sy = oy;
            if (rot == 90) {
                sx = oy;
                sy = height - 1 - ox;
            } else if (rot == 180) {
                sx = width - 1 - ox;
                sy = height - 1 - oy;
            } else if (rot == 270) {
                sx = width - 1 - oy;
                sy = ox;
            }
            int y_val = y_plane[sy * width + sx];
            int uv_idx = (sy >> 1) * width + (sx & ~1);
            int v_val = (int)vu_plane[uv_idx] - 128;
            int u_val = (int)vu_plane[uv_idx + 1] - 128;

            int r = y_val + ((1436 * v_val) >> 10);
            int g = y_val - ((352 * u_val + 731 * v_val) >> 10);
            int b = y_val + ((1815 * u_val) >> 10);

            rgb_row[ox * 3 + 0] = clamp_u8(r);
            rgb_row[ox * 3 + 1] = clamp_u8(g);
            rgb_row[ox * 3 + 2] = clamp_u8(b);
        }
        jpeg_write_scanlines(&cinfo, row_ptr, 1);
    }

    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);
    free(rgb_row);

    if (dest.overflow || *out_sz == 0) {
        free(jpeg_buf);
        *out_buf = NULL;
        *out_sz = 0;
        return -1;
    }
    *out_buf = jpeg_buf;
    return 0;
}

/* ========================================================================= */
/* Per-device camera HAL state                                               */
/* ========================================================================= */

static Mutex gHalLock;
static int gActiveCamId = -1;

struct IonPool {
    int ion_fd;
    int share_fd;
    void *handle;
    uint8_t *base;
    size_t total_size;
    size_t buf_size;
    int count;
};

struct RecordingSlot {
    camera_memory_t *mem;
};

static const int MAX_REC_SLOTS = 8;
static const int V4L2_BUF_COUNT = 4;

struct MesonaCameraDevice {
    camera_device_t base;
    int camera_id;

    int server_fd;
    int video_fd;
    int config_fd;
    bool hardware_open;
    bool flash_inited;

    pthread_t server_thread;
    volatile bool server_running;
    bool server_thread_started;

    pthread_t preview_thread;
    volatile bool preview_running;
    bool preview_thread_started;

    pthread_t af_thread;
    volatile bool af_running;
    bool af_thread_started;

    pthread_t snap_thread;
    volatile bool snap_running;
    bool snap_thread_started;

    Mutex state_lock;
    Mutex v4l2_lock;
    Mutex frame_lock;
    Mutex rec_lock;

    struct preview_stream_ops *window;
    bool window_configured;
    int win_w;
    int win_h;

    camera_notify_callback notify_cb;
    camera_data_callback data_cb;
    camera_data_timestamp_callback data_cb_ts;
    camera_request_memory request_mem;
    void *cb_cookie;
    int32_t msg_enabled;

    CameraParameters params;
    int preview_w;
    int preview_h;
    int picture_w;
    int picture_h;
    int rotation;
    int jpeg_quality;
    int flash_mode;

    bool recording_active;
    RecordingSlot rec_slots[MAX_REC_SLOTS];

    bool v4l2_streaming;
    int pipe_in_w;
    int pipe_in_h;
    int pipe_out_w;
    int pipe_out_h;
    IonPool ion_pool;

    uint8_t *cached_frame;
    size_t cached_frame_cap;
    int cached_w;
    int cached_h;
    bool has_cached_frame;
};

static MesonaCameraDevice *from_hw(struct camera_device *dev) {
    return (MesonaCameraDevice *)dev;
}

/* ========================================================================= */
/* ION buffer pool helper                                                    */
/* ========================================================================= */

static void free_ion_pool(IonPool *p) {
    if (p->base && p->total_size > 0) {
        munmap(p->base, p->total_size);
    }
    p->base = NULL;
    p->total_size = 0;
    if (p->share_fd >= 0) {
        close(p->share_fd);
        p->share_fd = -1;
    }
    if (p->ion_fd >= 0) {
        if (p->handle != NULL) {
            struct k_ion_handle_data hd;
            hd.handle = p->handle;
            ioctl(p->ion_fd, K_ION_IOC_FREE, &hd);
            p->handle = NULL;
        }
        close(p->ion_fd);
        p->ion_fd = -1;
    }
    p->buf_size = 0;
    p->count = 0;
}

static int alloc_ion_pool(IonPool *p, size_t buf_sz, int count) {
    memset(p, 0, sizeof(*p));
    p->ion_fd = -1;
    p->share_fd = -1;
    p->buf_size = PAGE_ALIGN_SZ(buf_sz);
    p->count = count;
    p->total_size = p->buf_size * (size_t)count;

    p->ion_fd = open("/dev/ion", O_RDWR);
    if (p->ion_fd < 0) {
        ALOGE("alloc_ion_pool: open(/dev/ion) failed: %s (%d)", strerror(errno), errno);
        return -errno;
    }

    struct k_ion_allocation_data alloc_data;
    memset(&alloc_data, 0, sizeof(alloc_data));
    alloc_data.len = p->total_size;
    alloc_data.align = 4096;
    alloc_data.heap_mask = ION_CAMERA_HEAP_BIT;
    alloc_data.flags = 0; /* uncached */
    if (ioctl(p->ion_fd, K_ION_IOC_ALLOC, &alloc_data) < 0 || !alloc_data.handle) {
        int err = errno ? -errno : -ENOMEM;
        ALOGE("alloc_ion_pool: ION_IOC_ALLOC(len=%zu, heap=0x%x) failed: %s (%d)",
              p->total_size, alloc_data.heap_mask, strerror(errno), errno);
        free_ion_pool(p);
        return err;
    }
    p->handle = alloc_data.handle;

    struct k_ion_fd_data fd_data;
    memset(&fd_data, 0, sizeof(fd_data));
    fd_data.handle = p->handle;
    fd_data.fd = -1;
    if (ioctl(p->ion_fd, K_ION_IOC_SHARE, &fd_data) < 0 || fd_data.fd < 0) {
        int err = errno ? -errno : -EINVAL;
        ALOGE("alloc_ion_pool: ION_IOC_SHARE failed: %s (%d)", strerror(errno), errno);
        free_ion_pool(p);
        return err;
    }
    p->share_fd = fd_data.fd;

    void *ptr = mmap(NULL, p->total_size, PROT_READ | PROT_WRITE, MAP_SHARED, p->share_fd, 0);
    if (ptr == MAP_FAILED) {
        int err = errno ? -errno : -ENOMEM;
        ALOGE("alloc_ion_pool: mmap(%zu) failed: %s (%d)", p->total_size, strerror(errno), errno);
        free_ion_pool(p);
        return err;
    }
    p->base = (uint8_t *)ptr;
    memset(p->base, 0, p->total_size);
    ALOGI("alloc_ion_pool: allocated %d x %zu bytes (total %zu, fd=%d)",
          count, p->buf_size, p->total_size, p->share_fd);
    return 0;
}

/* ========================================================================= */
/* Background MSM V4L2 server event handler (/dev/video100)                  */
/* ========================================================================= */

static void *server_event_worker(void *arg) {
    MesonaCameraDevice *cam = (MesonaCameraDevice *)arg;
    int fd = cam->server_fd;

    struct k_v4l2_event_subscription sub;
    memset(&sub, 0, sizeof(sub));
    sub.type = V4L2_EVENT_ALL;
    int rc = ioctl(fd, K_VIDIOC_SUBSCRIBE_EVENT, &sub);
    ALOGI("server_event_worker: started on fd=%d, subscribe rc=%d (errno=%d)", fd, rc, errno);

    while (cam->server_running) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLPRI | POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, 50);
        if (pr <= 0 || !cam->server_running) continue;

        if (pfd.revents & (POLLPRI | POLLIN)) {
            struct k_v4l2_event ev;
            memset(&ev, 0, sizeof(ev));
            if (ioctl(fd, K_VIDIOC_DQEVENT, &ev) < 0) {
                continue;
            }
            int q_idx = ev.u.data[0];

            uint8_t val_buf[512];
            memset(val_buf, 0, sizeof(val_buf));
            struct k_msm_isp_event_ctrl u_ev;
            memset(&u_ev, 0, sizeof(u_ev));
            u_ev.isp_data.ctrl.queue_idx = q_idx;
            u_ev.isp_data.ctrl.value = val_buf;

            struct k_msm_camera_v4l2_ioctl_t v4l2_ioctl;
            v4l2_ioctl.ioctl_ptr = &u_ev;
            int pay_rc = ioctl(fd, K_MSM_CAM_V4L2_IOCTL_GET_EVENT_PAYLOAD, &v4l2_ioctl);
            if (pay_rc == 0) {
                struct k_msm_ctrl_cmd cmd;
                memset(&cmd, 0, sizeof(cmd));
                cmd.type = u_ev.isp_data.ctrl.type;
                cmd.queue_idx = q_idx;
                cmd.evt_id = u_ev.isp_data.ctrl.evt_id;
                cmd.status = 1; /* CAMERA_STATUS_SUCCESS */
                if (u_ev.isp_data.ctrl.type == 0 &&
                    u_ev.isp_data.ctrl.length >= sizeof(struct k_img_plane_info)) {
                    struct k_img_plane_info *pi = (struct k_img_plane_info *)val_buf;
                    uint32_t y_sz = pi->width * pi->height;
                    uint32_t total_sz = y_sz * 3 / 2;
                    pi->num_planes = 1;
                    pi->sp_y_offset = 0;
                    pi->vpe_can_use = 0;
                    memset(pi->plane, 0, sizeof(pi->plane));
                    pi->plane[0].plane_id = 0;
                    pi->plane[0].offset = y_sz;
                    pi->plane[0].size = total_sz;
                    cmd.value = pi;
                    cmd.length = sizeof(*pi);
                    ALOGI("server_event_worker: VID_CAP_TYPE %ux%u y_off=0 cbcr_off=%u sz=%u",
                          pi->width, pi->height, y_sz, total_sz);
                }
                v4l2_ioctl.ioctl_ptr = &cmd;
                int ack_rc = ioctl(fd, K_MSM_CAM_V4L2_IOCTL_CTRL_CMD_DONE, &v4l2_ioctl);
                ALOGI("server_event_worker: q_idx=%d type=%u evt=%u done_rc=%d",
                      q_idx, cmd.type, cmd.evt_id, ack_rc);
            } else {
                ALOGW("server_event_worker: GET_EVENT_PAYLOAD q_idx=%d failed rc=%d errno=%d",
                      q_idx, pay_rc, errno);
            }
        }
    }
    ALOGI("server_event_worker: exiting");
    return NULL;
}

/* ========================================================================= */
/* VFE7x27a & Sensor Kernel Configuration                                    */
/* ========================================================================= */

static void subscribe_config_events(int conf_fd) {
    if (conf_fd < 0) return;
    struct k_v4l2_event_subscription sub;
    memset(&sub, 0, sizeof(sub));
    sub.type = V4L2_EVENT_ALL;
    int rc = ioctl(conf_fd, K_VIDIOC_SUBSCRIBE_EVENT, &sub);
    ALOGI("subscribe_config_events(fd=%d): rc=%d (errno=%d)", conf_fd, rc, errno);
}

static void drain_config_events(int conf_fd, const char *tag, int wait_ms) {
    if (conf_fd < 0) return;
    int elapsed = 0;
    int cnt = 0;
    while (elapsed <= wait_ms && cnt < 16) {
        struct pollfd pfd;
        pfd.fd = conf_fd;
        pfd.events = POLLPRI | POLLIN;
        pfd.revents = 0;
        int step = (cnt == 0 && wait_ms > 0) ? 40 : 10;
        int pr = poll(&pfd, 1, step);
        if (pr <= 0) {
            elapsed += step;
            continue;
        }
        if (!(pfd.revents & (POLLPRI | POLLIN))) break;

        struct k_v4l2_event ev;
        struct k_msm_isp_event_ctrl u_isp;
        uint8_t dummy_data[1024];
        memset(&ev, 0, sizeof(ev));
        memset(&u_isp, 0, sizeof(u_isp));
        memset(dummy_data, 0, sizeof(dummy_data));
        u_isp.isp_data.isp_msg.data = dummy_data;
        *((uint32_t *)ev.u.data) = (uint32_t)(uintptr_t)&u_isp;

        if (ioctl(conf_fd, K_VIDIOC_DQEVENT, &ev) < 0) {
            break;
        }
        cnt++;
        ALOGV("drain_config_events[%s] #%d: type=0x%x msg_id=%u frame_id=%u",
              tag, cnt, ev.type, u_isp.isp_data.isp_msg.msg_id,
              u_isp.isp_data.isp_msg.frame_id);
    }
}

static int send_vfe_general_cmd_retry(int conf_fd, int32_t id, void *val, uint16_t len,
                                      const char *name) {
    struct k_msm_isp_cmd isp_cmd;
    memset(&isp_cmd, 0, sizeof(isp_cmd));
    isp_cmd.id = id;
    isp_cmd.length = len;
    isp_cmd.value = val;

    struct k_msm_vfe_cfg_cmd cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.cmd_type = 0; /* CMD_GENERAL */
    cfg.length = sizeof(isp_cmd);
    cfg.value = &isp_cmd;

    int rc = -1;
    int tries = 0;
    for (int r = 0; r < 30; r++) {
        tries = r + 1;
        errno = 0;
        rc = ioctl(conf_fd, K_MSM_CAM_IOCTL_CONFIG_VFE, &cfg);
        if (rc == 0 || errno != EAGAIN) break;
        usleep(20000);
    }
    ALOGI("VFE %s (id=%d, len=%u) -> rc=%d (errno=%d, tries=%d)",
          name, id, (unsigned)len, rc, errno, tries);
    return rc;
}

static int sensor_set_mode_hw(int config_fd, int camera_id, int mode, int res) {
    uint8_t buf[512];
    memset(buf, 0, sizeof(buf));
    uint32_t *u = (uint32_t *)buf;
    u[0] = K_CFG_SET_MODE;
    u[1] = (uint32_t)mode;
    u[2] = (uint32_t)res;
    errno = 0;
    int rc = ioctl(config_fd, K_MSM_CAM_IOCTL_SENSOR_IO_CFG, buf);
    ALOGI("sensor_set_mode_hw(cam=%d, mode=%d, res=%d) -> rc=%d (errno=%d)",
          camera_id, mode, res, rc, errno);
    return (rc >= 0) ? 0 : -errno;
}

static int flash_ctrl_hw(MesonaCameraDevice *cam, int ledmode, int led_state) {
    if (cam->camera_id != 0 || cam->config_fd < 0) return -EINVAL;
    if (!cam->flash_inited && led_state != K_LED_STATE_INIT && led_state != K_LED_STATE_RELEASE) {
        struct k_flash_ctrl_data init_fi;
        memset(&init_fi, 0, sizeof(init_fi));
        init_fi.flashtype = 0;
        init_fi.ledmode = ledmode;
        init_fi.ctrl_data.led_state = K_LED_STATE_INIT;
        if (ioctl(cam->config_fd, K_MSM_CAM_IOCTL_FLASH_CTRL, &init_fi) == 0) {
            cam->flash_inited = true;
        }
    }
    struct k_flash_ctrl_data fi;
    memset(&fi, 0, sizeof(fi));
    fi.flashtype = 0;
    fi.ledmode = ledmode;
    fi.ctrl_data.led_state = led_state;
    int rc = ioctl(cam->config_fd, K_MSM_CAM_IOCTL_FLASH_CTRL, &fi);
    ALOGI("flash_ctrl_hw(mode=%d, state=%d) -> rc=%d (errno=%d)", ledmode, led_state, rc, errno);
    if (led_state == K_LED_STATE_RELEASE) {
        cam->flash_inited = false;
    }
    return rc;
}

static void stop_v4l2_pipeline_locked(MesonaCameraDevice *cam) {
    if (!cam->v4l2_streaming && cam->ion_pool.ion_fd < 0) return;

    if (cam->config_fd >= 0) {
        struct k_msm_isp_cmd stop_isp;
        memset(&stop_isp, 0, sizeof(stop_isp));
        stop_isp.id = 65; /* VFE_CMD_STOP */
        struct k_msm_vfe_cfg_cmd stop_cfg;
        memset(&stop_cfg, 0, sizeof(stop_cfg));
        stop_cfg.cmd_type = 0;
        stop_cfg.length = sizeof(stop_isp);
        stop_cfg.value = &stop_isp;
        int rc = ioctl(cam->config_fd, K_MSM_CAM_IOCTL_CONFIG_VFE, &stop_cfg);
        ALOGI("stop_v4l2_pipeline: VFE_CMD_STOP -> rc=%d (errno=%d)", rc, errno);
    }

    if (cam->video_fd >= 0) {
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        ioctl(cam->video_fd, VIDIOC_STREAMOFF, &type);
        struct v4l2_requestbuffers req;
        memset(&req, 0, sizeof(req));
        req.count = 0;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        req.memory = V4L2_MEMORY_USERPTR;
        ioctl(cam->video_fd, VIDIOC_REQBUFS, &req);
    }

    free_ion_pool(&cam->ion_pool);
    cam->v4l2_streaming = false;
    ALOGI("stop_v4l2_pipeline: stopped");
}

static int start_v4l2_pipeline_locked(MesonaCameraDevice *cam,
                                      int in_w, int in_h, int out_w, int out_h) {
    if (cam->v4l2_streaming) return 0;
    if (cam->video_fd < 0 || cam->config_fd < 0) return -ENODEV;

    ALOGI("start_v4l2_pipeline: cam=%d in=%dx%d out=%dx%d",
          cam->camera_id, in_w, in_h, out_w, out_h);

    uint32_t vfe_output_mode = 0x40; /* VFE_OUTPUTS_PREVIEW */
    ioctl(cam->config_fd, K_MSM_CAM_IOCTL_SET_VFE_OUTPUT_TYPE, &vfe_output_mode);
    ioctl(cam->video_fd, K_MSM_CAM_IOCTL_SET_VFE_OUTPUT_TYPE, &vfe_output_mode);

    struct v4l2_streamparm parm;
    memset(&parm, 0, sizeof(parm));
    parm.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    parm.parm.capture.extendedmode = 1; /* MSM_V4L2_EXT_CAPTURE_MODE_PREVIEW */
    if (ioctl(cam->video_fd, VIDIOC_S_PARM, &parm) < 0) {
        ALOGW("start_v4l2_pipeline: VIDIOC_S_PARM failed: %s (%d)", strerror(errno), errno);
    }

    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = out_w;
    fmt.fmt.pix.height = out_h;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_NV21;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;
    if (ioctl(cam->video_fd, VIDIOC_S_FMT, &fmt) < 0) {
        ALOGE("start_v4l2_pipeline: VIDIOC_S_FMT(%dx%d NV21) failed: %s (%d)",
              out_w, out_h, strerror(errno), errno);
        return -errno;
    }
    out_w = (int)fmt.fmt.pix.width;
    out_h = (int)fmt.fmt.pix.height;

    size_t buf_sz = (size_t)out_w * out_h * 3 / 2;
    int rc = alloc_ion_pool(&cam->ion_pool, buf_sz, V4L2_BUF_COUNT);
    if (rc < 0) {
        return rc;
    }

    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = V4L2_BUF_COUNT;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_USERPTR;
    if (ioctl(cam->video_fd, VIDIOC_REQBUFS, &req) < 0 || req.count == 0) {
        ALOGE("start_v4l2_pipeline: VIDIOC_REQBUFS USERPTR failed: %s (%d)",
              strerror(errno), errno);
        free_ion_pool(&cam->ion_pool);
        return -EINVAL;
    }

    unsigned int nbufs = req.count < (unsigned int)V4L2_BUF_COUNT ? req.count : (unsigned int)V4L2_BUF_COUNT;
    for (unsigned int i = 0; i < nbufs; i++) {
        struct v4l2_buffer buf;
        memset(&buf, 0, sizeof(buf));
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_USERPTR;
        buf.index = i;
        buf.m.userptr = (unsigned long)cam->ion_pool.share_fd;
        buf.reserved = (uint32_t)(i * cam->ion_pool.buf_size);
        buf.length = (uint32_t)cam->ion_pool.buf_size;
        if (ioctl(cam->video_fd, VIDIOC_QBUF, &buf) < 0) {
            ALOGE("start_v4l2_pipeline: VIDIOC_QBUF(%u) failed: %s (%d)",
                  i, strerror(errno), errno);
            free_ion_pool(&cam->ion_pool);
            return -errno;
        }
    }

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(cam->video_fd, VIDIOC_STREAMON, &type) < 0) {
        ALOGE("start_v4l2_pipeline: VIDIOC_STREAMON failed: %s (%d)", strerror(errno), errno);
        free_ion_pool(&cam->ion_pool);
        return -errno;
    }

    subscribe_config_events(cam->config_fd);
    int reset_rc = send_vfe_general_cmd_retry(cam->config_fd, 2, NULL, 0, "VFE_CMD_RESET");
    if (reset_rc == 0) {
        usleep(20000);
        drain_config_events(cam->config_fd, "after_RESET", 50);
    }

    uint32_t yuv_clks = (uint32_t)(in_w * 2);
    uint32_t camif_buf[8];
    memset(camif_buf, 0, sizeof(camif_buf));
    /* CSIC1 (rear isx006, 2-lane) uses 0x0100; CSIC0 (front mt9v115, 1-lane) uses 0x0040 */
    camif_buf[0] = (cam->camera_id == 0) ? 0x0100u : 0x0040u;
    camif_buf[1] = 0;
    camif_buf[2] = yuv_clks | ((uint32_t)in_h << 14);
    camif_buf[3] = yuv_clks - 1;
    camif_buf[4] = (uint32_t)(in_h - 1);
    camif_buf[5] = 0xffffffffu;
    camif_buf[6] = 0;
    camif_buf[7] = 0x0fffffffu;
    send_vfe_general_cmd_retry(cam->config_fd, 7, camif_buf, sizeof(camif_buf), "VFE_CMD_CAMIF_CFG");

    uint32_t demux_buf[3] = { 0x0e, 0x00800080u, 0x00800080u };
    send_vfe_general_cmd_retry(cam->config_fd, 11, demux_buf, sizeof(demux_buf), "VFE_CMD_DEMUX_CFG");

    uint32_t skip_buf[2] = { 0x3fffffffu, 0x3fffffffu };
    send_vfe_general_cmd_retry(cam->config_fd, 27, skip_buf, sizeof(skip_buf), "VFE_CMD_FRAME_SKIP_CFG");

    uint32_t active_buf[2] = { yuv_clks - 1u, (uint32_t)(in_h - 1) };
    send_vfe_general_cmd_retry(cam->config_fd, 129, active_buf, sizeof(active_buf), "VFE_CMD_ACTIVE_REGION_CFG");

    uint32_t fov_buf[2] = { (uint32_t)(in_w - 1), (uint32_t)(in_h - 1) };
    send_vfe_general_cmd_retry(cam->config_fd, 12, fov_buf, sizeof(fov_buf), "VFE_CMD_FOV_CFG");

    uint32_t chroma_subs = 0x01;
    send_vfe_general_cmd_retry(cam->config_fd, 25, &chroma_subs, sizeof(chroma_subs), "VFE_CMD_CHROMA_SUBS_CFG");

    uint32_t clamp_buf[2] = { 0x00ffffffu, 0x00000000u };
    send_vfe_general_cmd_retry(cam->config_fd, 26, clamp_buf, sizeof(clamp_buf), "VFE_CMD_OUT_CLAMP_CFG");

    struct {
        uint32_t input_source:1;
        uint32_t mode_of_operation:1;
        uint32_t snap_number:4;
        uint32_t reserved1:26;
        uint32_t modules_enable;
        uint32_t last_pixel:12;
        uint32_t reserved2:4;
        uint32_t last_line:12;
        uint32_t reserved3:4;
    } start_cmd;
    memset(&start_cmd, 0, sizeof(start_cmd));
    start_cmd.input_source = 0;
    start_cmd.mode_of_operation = 0;
    start_cmd.snap_number = 8;
    start_cmd.modules_enable = 0x40;
    start_cmd.last_pixel = (uint32_t)(in_w - 1);
    start_cmd.last_line = (uint32_t)(in_h - 1);
    int op_rc = send_vfe_general_cmd_retry(cam->config_fd, 5, &start_cmd, sizeof(start_cmd), "VFE_CMD_OPERATION_CFG");

    static const int16_t poly_coeffs[64] = {
        0x000, 0x06f, 0x132, 0x05f, 0x001, 0x07f, 0x12f, 0x051,
        0x002, 0x090, 0x12a, 0x044, 0x004, 0x0a1, 0x124, 0x037,
        0x006, 0x0b3, 0x11b, 0x02c, 0x008, 0x0c4, 0x110, 0x024,
        0x00c, 0x0d5, 0x103, 0x01c, 0x010, 0x0e5, 0x0f5, 0x016,
        0x015, 0x0f5, 0x0e5, 0x011, 0x01c, 0x103, 0x0d5, 0x00c,
        0x024, 0x110, 0x0c4, 0x008, 0x02d, 0x11b, 0x0b3, 0x005,
        0x038, 0x124, 0x0a1, 0x003, 0x044, 0x12a, 0x090, 0x002,
        0x051, 0x12f, 0x07f, 0x001, 0x05f, 0x132, 0x06f, 0x000
    };
    uint32_t scale2_buf[72];
    memset(scale2_buf, 0, sizeof(scale2_buf));
    uint32_t dim_in = ((uint32_t)in_h << 16) | (uint32_t)in_w;
    uint32_t dim_out = ((uint32_t)out_h << 16) | (uint32_t)out_w;
    bool need_scale_w = (in_w != out_w);
    bool need_scale_h = (in_h != out_h);
    scale2_buf[0] = 0x00c0u | (need_scale_w ? 0x0002u : 0u) | (need_scale_h ? 0x0008u : 0u);
    scale2_buf[1] = dim_in;
    scale2_buf[2] = dim_out;
    scale2_buf[3] = dim_in;
    scale2_buf[4] = (((uint32_t)(out_h / 2)) << 16) | (uint32_t)(out_w / 2);
    scale2_buf[5] = 0;
    scale2_buf[6] = 0x80000000u | dim_out;
    scale2_buf[7] = dim_out;
    for (int i = 0; i < 16; i++) {
        int16_t c0 = poly_coeffs[i * 4 + 0];
        int16_t c1 = poly_coeffs[i * 4 + 1];
        int16_t c2 = poly_coeffs[i * 4 + 2];
        int16_t c3 = poly_coeffs[i * 4 + 3];
        uint32_t w0 = (uint32_t)((c0 >> 2) & 0xff);
        uint32_t w1 = ((uint32_t)(c3 & 0x3ff)) |
                      (((uint32_t)(c2 & 0x3ff)) << 10) |
                      (((uint32_t)(c1 & 0x3ff)) << 20) |
                      (((uint32_t)(c0 & 0x3)) << 30);
        scale2_buf[8 + i * 2] = w0;
        scale2_buf[8 + i * 2 + 1] = w1;
        scale2_buf[40 + i * 2] = w0;
        scale2_buf[40 + i * 2 + 1] = w1;
    }
    send_vfe_general_cmd_retry(cam->config_fd, 135, scale2_buf, sizeof(scale2_buf), "VFE_CMD_SCALE_OUTPUT2_CONFIG");

    uint32_t axiout_buf[42];
    memset(axiout_buf, 0, sizeof(axiout_buf));
    int width_words = (out_w + 7) / 8;
    int h_y = out_h;
    int h_cbcr = (out_h + 1) / 2;
    uint32_t part1_y = ((width_words & 0x3ff) << 16) | (h_y & 0xfff);
    uint32_t part2_y = ((width_words & 0xfff) << 14) | ((h_y & 0xfff) << 2) | 1;
    uint32_t part1_cbcr = ((width_words & 0x3ff) << 16) | (h_cbcr & 0xfff);
    uint32_t part2_cbcr = ((width_words & 0xfff) << 14) | ((h_cbcr & 0xfff) << 2) | 1;
    axiout_buf[0] = 1; /* Output 2 only */
    axiout_buf[1] = part1_y;
    axiout_buf[2] = part2_y;
    axiout_buf[3] = part1_cbcr;
    axiout_buf[4] = part2_cbcr;
    axiout_buf[5] = part1_y;
    axiout_buf[6] = part2_y;
    axiout_buf[7] = part1_cbcr;
    axiout_buf[8] = part2_cbcr;

    struct k_msm_isp_cmd axi_isp;
    memset(&axi_isp, 0, sizeof(axi_isp));
    axi_isp.id = 6; /* VFE_CMD_AXI_OUT_CFG */
    axi_isp.length = 164;
    axi_isp.value = axiout_buf;

    struct k_msm_vfe_cfg_cmd axi_cfg;
    memset(&axi_cfg, 0, sizeof(axi_cfg));
    axi_cfg.cmd_type = 0x100; /* CMD_AXI_CFG_PRIM */
    axi_cfg.length = sizeof(axi_isp);
    axi_cfg.value = &axi_isp;

    int axi_rc = ioctl(cam->config_fd, K_MSM_CAM_IOCTL_AXI_CONFIG, &axi_cfg);
    ALOGI("VFE AXI_CONFIG -> rc=%d (errno=%d)", axi_rc, errno);

    usleep(30000);
    int start_rc = send_vfe_general_cmd_retry(cam->config_fd, 3, &start_cmd, sizeof(start_cmd), "VFE_CMD_START");
    drain_config_events(cam->config_fd, "after_START", 200);

    if (op_rc != 0 || axi_rc != 0 || start_rc != 0) {
        ALOGE("start_v4l2_pipeline: VFE pipeline failed (op=%d axi=%d start=%d)",
              op_rc, axi_rc, start_rc);
        stop_v4l2_pipeline_locked(cam);
        return -EIO;
    }

    cam->pipe_in_w = in_w;
    cam->pipe_in_h = in_h;
    cam->pipe_out_w = out_w;
    cam->pipe_out_h = out_h;
    cam->v4l2_streaming = true;
    ALOGI("start_v4l2_pipeline: SUCCESS (%dx%d -> %dx%d)", in_w, in_h, out_w, out_h);
    return 0;
}

static int dequeue_one_frame_locked(MesonaCameraDevice *cam, uint8_t *dst, size_t dst_sz,
                                    int timeout_ms) {
    if (!cam->v4l2_streaming || cam->video_fd < 0) return -EINVAL;

    struct v4l2_buffer vbuf;
    memset(&vbuf, 0, sizeof(vbuf));
    vbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    vbuf.memory = V4L2_MEMORY_USERPTR;

    int64_t t0 = now_monotonic_ns();
    int dq_rc = -1;
    while ((now_monotonic_ns() - t0) < (int64_t)timeout_ms * 1000000LL) {
        errno = 0;
        dq_rc = ioctl(cam->video_fd, VIDIOC_DQBUF, &vbuf);
        if (dq_rc == 0) break;
        if (errno != EAGAIN && errno != EINTR) {
            return -errno;
        }
        usleep(4000);
    }
    if (dq_rc < 0) {
        return -ETIMEDOUT;
    }

    int rc = -EFAULT;
    unsigned int idx = vbuf.index;
    size_t frame_bytes = (size_t)cam->pipe_out_w * cam->pipe_out_h * 3 / 2;
    if (idx < (unsigned int)cam->ion_pool.count && cam->ion_pool.base && dst && dst_sz >= frame_bytes) {
        const uint8_t *src = cam->ion_pool.base + idx * cam->ion_pool.buf_size;
        memcpy(dst, src, frame_bytes);
        rc = 0;
    }

    vbuf.m.userptr = (unsigned long)cam->ion_pool.share_fd;
    vbuf.reserved = (uint32_t)(idx * cam->ion_pool.buf_size);
    vbuf.length = (uint32_t)cam->ion_pool.buf_size;
    if (ioctl(cam->video_fd, VIDIOC_QBUF, &vbuf) < 0) {
        ALOGW("dequeue_one_frame_locked: VIDIOC_QBUF(%u) failed: %s", idx, strerror(errno));
    }
    return rc;
}

/* ========================================================================= */
/* Preview delivery thread                                                   */
/* ========================================================================= */

static void render_to_window(MesonaCameraDevice *cam, const uint8_t *nv21, int w, int h) {
    struct preview_stream_ops *win = NULL;
    bool need_cfg = false;
    {
        Mutex::Autolock l(cam->state_lock);
        win = cam->window;
        if (win && (!cam->window_configured || cam->win_w != w || cam->win_h != h)) {
            need_cfg = true;
        }
    }
    if (!win) return;

    if (need_cfg) {
        int min_undeq = 1;
        win->set_buffers_geometry(win, w, h, HAL_PIXEL_FORMAT_YCrCb_420_SP);
        win->set_usage(win, GRALLOC_USAGE_SW_WRITE_OFTEN);
        if (win->get_min_undequeued_buffer_count(win, &min_undeq) != 0 || min_undeq < 1) {
            min_undeq = 1;
        }
        int buf_cnt = min_undeq + 3;
        if (buf_cnt < 4) buf_cnt = 4;
        win->set_buffer_count(win, buf_cnt);
        win->set_crop(win, 0, 0, w, h);
        Mutex::Autolock l(cam->state_lock);
        if (cam->window == win) {
            cam->window_configured = true;
            cam->win_w = w;
            cam->win_h = h;
        }
    }

    buffer_handle_t *buf = NULL;
    int stride = 0;
    if (win->dequeue_buffer(win, &buf, &stride) != 0 || !buf) {
        return;
    }

    void *vaddr = NULL;
    Rect bounds(w, h);
    if (GraphicBufferMapper::get().lock(*buf, GRALLOC_USAGE_SW_WRITE_OFTEN, bounds, &vaddr) == OK && vaddr) {
        uint8_t *dst = (uint8_t *)vaddr;
        int dst_stride = (stride > w) ? stride : w;
        for (int y = 0; y < h; y++) {
            memcpy(dst + y * dst_stride, nv21 + y * w, (size_t)w);
        }
        const uint8_t *src_uv = nv21 + (size_t)w * h;
        uint8_t *dst_uv = dst + (size_t)dst_stride * h;
        for (int y = 0; y < h / 2; y++) {
            memcpy(dst_uv + y * dst_stride, src_uv + y * w, (size_t)w);
        }
        GraphicBufferMapper::get().unlock(*buf);
        win->enqueue_buffer(win, buf);
    } else {
        win->cancel_buffer(win, buf);
    }
}

static void cache_latest_frame(MesonaCameraDevice *cam, const uint8_t *nv21, int w, int h) {
    size_t sz = (size_t)w * h * 3 / 2;
    Mutex::Autolock l(cam->frame_lock);
    if (sz > cam->cached_frame_cap) {
        uint8_t *new_buf = (uint8_t *)realloc(cam->cached_frame, sz);
        if (!new_buf) return;
        cam->cached_frame = new_buf;
        cam->cached_frame_cap = sz;
    }
    memcpy(cam->cached_frame, nv21, sz);
    cam->cached_w = w;
    cam->cached_h = h;
    cam->has_cached_frame = true;
}

static void *preview_worker(void *arg) {
    MesonaCameraDevice *cam = (MesonaCameraDevice *)arg;
    int pw, ph;
    {
        Mutex::Autolock l(cam->state_lock);
        pw = cam->preview_w;
        ph = cam->preview_h;
    }

    int in_w = (cam->camera_id == 0) ? 1280 : 640;
    int in_h = (cam->camera_id == 0) ? 960 : 480;

    {
        Mutex::Autolock l(cam->v4l2_lock);
        if (sensor_set_mode_hw(cam->config_fd, cam->camera_id, 0,
                               (cam->camera_id == 0) ? 1 : 0) < 0) {
            ALOGE("preview_worker: sensor_set_mode_hw failed");
        }
        int rc = start_v4l2_pipeline_locked(cam, in_w, in_h, pw, ph);
        if (rc < 0) {
            ALOGE("preview_worker: start_v4l2_pipeline_locked failed: %d", rc);
            cam->preview_running = false;
            return NULL;
        }
    }

    size_t nv21_sz = (size_t)pw * ph * 3 / 2;
    uint8_t *frame_buf = (uint8_t *)malloc(nv21_sz);
    if (!frame_buf) {
        Mutex::Autolock l(cam->v4l2_lock);
        stop_v4l2_pipeline_locked(cam);
        cam->preview_running = false;
        return NULL;
    }

    int delivered = 0;
    while (cam->preview_running) {
        int dq_rc;
        {
            Mutex::Autolock l(cam->v4l2_lock);
            dq_rc = dequeue_one_frame_locked(cam, frame_buf, nv21_sz, 200);
        }
        if (!cam->preview_running) break;
        if (dq_rc != 0) {
            usleep(10000);
            continue;
        }

        if (delivered == 0) {
            const uint8_t *uvp = frame_buf + (size_t)pw * ph;
            ALOGI("preview_worker: delivered frame #1 (%dx%d) Y=[%02x %02x %02x %02x] UV=[%02x %02x %02x %02x]",
                  pw, ph,
                  frame_buf[0], frame_buf[1], frame_buf[2], frame_buf[3],
                  uvp[0], uvp[1], uvp[2], uvp[3]);
        } else if (delivered < 3) {
            ALOGI("preview_worker: delivered frame #%d (%dx%d)", delivered + 1, pw, ph);
        }
        delivered++;

        cache_latest_frame(cam, frame_buf, pw, ph);
        render_to_window(cam, frame_buf, pw, ph);

        camera_data_callback data_cb;
        camera_data_timestamp_callback data_cb_ts;
        camera_request_memory req_mem;
        void *cookie;
        int32_t msgs;
        bool rec;
        {
            Mutex::Autolock l(cam->state_lock);
            data_cb = cam->data_cb;
            data_cb_ts = cam->data_cb_ts;
            req_mem = cam->request_mem;
            cookie = cam->cb_cookie;
            msgs = cam->msg_enabled;
            rec = cam->recording_active;
        }

        if (req_mem && data_cb && (msgs & CAMERA_MSG_PREVIEW_FRAME)) {
            camera_memory_t *mem = req_mem(-1, nv21_sz, 1, cookie);
            if (mem && mem->data) {
                memcpy(mem->data, frame_buf, nv21_sz);
                data_cb(CAMERA_MSG_PREVIEW_FRAME, mem, 0, NULL, cookie);
                mem->release(mem);
            }
        }

        if (rec && req_mem && data_cb_ts && (msgs & CAMERA_MSG_VIDEO_FRAME)) {
            camera_memory_t *mem = req_mem(-1, nv21_sz, 1, cookie);
            if (mem && mem->data) {
                bool stored = false;
                {
                    Mutex::Autolock rl(cam->rec_lock);
                    for (int i = 0; i < MAX_REC_SLOTS; i++) {
                        if (!cam->rec_slots[i].mem) {
                            cam->rec_slots[i].mem = mem;
                            stored = true;
                            break;
                        }
                    }
                }
                if (stored) {
                    memcpy(mem->data, frame_buf, nv21_sz);
                    data_cb_ts(now_monotonic_ns(), CAMERA_MSG_VIDEO_FRAME, mem, 0, cookie);
                } else {
                    mem->release(mem);
                }
            }
        }
    }

    free(frame_buf);
    {
        Mutex::Autolock l(cam->v4l2_lock);
        stop_v4l2_pipeline_locked(cam);
    }
    ALOGI("preview_worker: stopped after %d frames", delivered);
    return NULL;
}

/* ========================================================================= */
/* Autofocus & Snapshot workers                                              */
/* ========================================================================= */

static void *autofocus_worker(void *arg) {
    MesonaCameraDevice *cam = (MesonaCameraDevice *)arg;
    if (cam->camera_id == 0 && cam->config_fd >= 0) {
        struct k_v4l2_control_roi ctrl;
        memset(&ctrl, 0, sizeof(ctrl));
        ctrl.id = K_V4L2_CID_AF;
        ctrl.value = K_AF_SAF;
        ioctl(cam->config_fd, K_MSM_CAM_IOCTL_SENSOR_V4L2_S_CTRL, &ctrl);

        for (int i = 0; i < 15 && cam->af_running; i++) {
            struct k_sensor_cfg_data cfg;
            memset(&cfg, 0, sizeof(cfg));
            cfg.cfgtype = K_CFG_GET_RC_AF_CHECK;
            if (ioctl(cam->config_fd, K_MSM_CAM_IOCTL_SENSOR_IO_CFG, &cfg) == 0 &&
                cfg.cfg.rc_af_check == 1) {
                break;
            }
            usleep(40000);
        }
    }

    if (cam->af_running) {
        camera_notify_callback ncb;
        void *cookie;
        int32_t msgs;
        {
            Mutex::Autolock l(cam->state_lock);
            ncb = cam->notify_cb;
            cookie = cam->cb_cookie;
            msgs = cam->msg_enabled;
        }
        if (ncb && (msgs & CAMERA_MSG_FOCUS)) {
            ncb(CAMERA_MSG_FOCUS, 1, 0, cookie);
        }
    }
    cam->af_running = false;
    return NULL;
}

static void *snapshot_worker(void *arg) {
    MesonaCameraDevice *cam = (MesonaCameraDevice *)arg;

    int pic_w, pic_h, rot, quality, fmode;
    {
        Mutex::Autolock l(cam->state_lock);
        pic_w = cam->picture_w;
        pic_h = cam->picture_h;
        rot = cam->rotation;
        quality = cam->jpeg_quality;
        fmode = cam->flash_mode;
    }

    /* Per HAL1 contract, take_picture stops preview before capture */
    if (cam->preview_thread_started) {
        cam->preview_running = false;
        pthread_join(cam->preview_thread, NULL);
        cam->preview_thread_started = false;
    }

    if (!cam->snap_running) return NULL;

    bool flash_fired = false;
    if (cam->camera_id == 0 && (fmode == K_LED_MODE_ON || fmode == K_LED_MODE_AUTO)) {
        bool want_flash = (fmode == K_LED_MODE_ON);
        if (fmode == K_LED_MODE_AUTO && cam->config_fd >= 0) {
            struct k_sensor_cfg_data cfg;
            memset(&cfg, 0, sizeof(cfg));
            cfg.cfgtype = K_CFG_GET_FLASH_STATE;
            if (ioctl(cam->config_fd, K_MSM_CAM_IOCTL_SENSOR_IO_CFG, &cfg) == 0 &&
                cfg.cfg.flash_state > 0) {
                want_flash = true;
            }
        }
        if (want_flash) {
            flash_ctrl_hw(cam, K_LED_MODE_ON, K_LED_STATE_HIGH);
            flash_fired = true;
            usleep(60000);
        }
    }

    int native_w = (cam->camera_id == 0) ? 1280 : 640;
    int native_h = (cam->camera_id == 0) ? 960 : 480;
    size_t native_sz = (size_t)native_w * native_h * 3 / 2;
    uint8_t *raw_nv21 = (uint8_t *)malloc(native_sz);
    bool got_frame = false;

    if (raw_nv21) {
        Mutex::Autolock l(cam->v4l2_lock);
        stop_v4l2_pipeline_locked(cam);
        if (start_v4l2_pipeline_locked(cam, native_w, native_h, native_w, native_h) == 0) {
            for (int f = 0; f < 2 && cam->snap_running; f++) {
                if (dequeue_one_frame_locked(cam, raw_nv21, native_sz, 1500) == 0) {
                    got_frame = true;
                }
            }
            stop_v4l2_pipeline_locked(cam);
        }
    }

    if (flash_fired) {
        flash_ctrl_hw(cam, K_LED_MODE_OFF, K_LED_STATE_OFF);
    }

    if (!got_frame && raw_nv21) {
        Mutex::Autolock fl(cam->frame_lock);
        if (cam->has_cached_frame && cam->cached_frame) {
            ALOGW("snapshot_worker: using cached preview frame %dx%d -> %dx%d",
                  cam->cached_w, cam->cached_h, native_w, native_h);
            scale_nv21(cam->cached_frame, cam->cached_w, cam->cached_h,
                       raw_nv21, native_w, native_h);
            got_frame = true;
        }
    }

    if (!cam->snap_running) {
        free(raw_nv21);
        return NULL;
    }

    camera_notify_callback ncb;
    camera_data_callback dcb;
    camera_request_memory req_mem;
    void *cookie;
    int32_t msgs;
    {
        Mutex::Autolock l(cam->state_lock);
        ncb = cam->notify_cb;
        dcb = cam->data_cb;
        req_mem = cam->request_mem;
        cookie = cam->cb_cookie;
        msgs = cam->msg_enabled;
    }

    if (ncb && (msgs & CAMERA_MSG_SHUTTER)) {
        ncb(CAMERA_MSG_SHUTTER, 0, 0, cookie);
    }

    uint8_t *final_nv21 = raw_nv21;
    uint8_t *scaled_nv21 = NULL;
    if (got_frame && (pic_w != native_w || pic_h != native_h)) {
        size_t pic_sz = (size_t)pic_w * pic_h * 3 / 2;
        scaled_nv21 = (uint8_t *)malloc(pic_sz);
        if (scaled_nv21) {
            scale_nv21(raw_nv21, native_w, native_h, scaled_nv21, pic_w, pic_h);
            final_nv21 = scaled_nv21;
        } else {
            pic_w = native_w;
            pic_h = native_h;
        }
    }


    uint8_t *jpeg_buf = NULL;
    size_t jpeg_sz = 0;
    if (got_frame && final_nv21) {
        if (encode_nv21_to_jpeg(final_nv21, pic_w, pic_h, quality, rot, &jpeg_buf, &jpeg_sz) != 0) {
            ALOGE("snapshot_worker: encode_nv21_to_jpeg failed");
        }
    }
    free(scaled_nv21);
    free(raw_nv21);

    if (jpeg_buf && jpeg_sz > 0 && req_mem && dcb && (msgs & CAMERA_MSG_COMPRESSED_IMAGE)) {
        camera_memory_t *mem = req_mem(-1, jpeg_sz, 1, cookie);
        if (mem && mem->data) {
            memcpy(mem->data, jpeg_buf, jpeg_sz);
            ALOGI("snapshot_worker: sending JPEG (%zu bytes, %dx%d rot=%d)",
                  jpeg_sz, pic_w, pic_h, rot);
            dcb(CAMERA_MSG_COMPRESSED_IMAGE, mem, 0, NULL, cookie);
            mem->release(mem);
        }
    } else if (ncb && (msgs & CAMERA_MSG_ERROR)) {
        ncb(CAMERA_MSG_ERROR, CAMERA_ERROR_UNKNOWN, 0, cookie);
    }

    free(jpeg_buf);
    cam->snap_running = false;
    return NULL;
}

/* ========================================================================= */
/* camera_device_ops_t implementation                                        */
/* ========================================================================= */

static int cam_set_preview_window(struct camera_device *dev, struct preview_stream_ops *window) {
    MesonaCameraDevice *cam = from_hw(dev);
    Mutex::Autolock l(cam->state_lock);
    cam->window = window;
    cam->window_configured = false;
    ALOGI("cam_set_preview_window(cam=%d): window=%p", cam->camera_id, window);
    return 0;
}

static void cam_set_callbacks(struct camera_device *dev,
                              camera_notify_callback notify_cb,
                              camera_data_callback data_cb,
                              camera_data_timestamp_callback data_cb_timestamp,
                              camera_request_memory get_memory,
                              void *user) {
    MesonaCameraDevice *cam = from_hw(dev);
    Mutex::Autolock l(cam->state_lock);
    cam->notify_cb = notify_cb;
    cam->data_cb = data_cb;
    cam->data_cb_ts = data_cb_timestamp;
    cam->request_mem = get_memory;
    cam->cb_cookie = user;
}

static void cam_enable_msg_type(struct camera_device *dev, int32_t msg_type) {
    MesonaCameraDevice *cam = from_hw(dev);
    Mutex::Autolock l(cam->state_lock);
    cam->msg_enabled |= msg_type;
}

static void cam_disable_msg_type(struct camera_device *dev, int32_t msg_type) {
    MesonaCameraDevice *cam = from_hw(dev);
    Mutex::Autolock l(cam->state_lock);
    cam->msg_enabled &= ~msg_type;
}

static int cam_msg_type_enabled(struct camera_device *dev, int32_t msg_type) {
    MesonaCameraDevice *cam = from_hw(dev);
    Mutex::Autolock l(cam->state_lock);
    return (cam->msg_enabled & msg_type) == msg_type;
}

static int cam_start_preview(struct camera_device *dev) {
    MesonaCameraDevice *cam = from_hw(dev);
    ALOGI("cam_start_preview(cam=%d)", cam->camera_id);

    if (cam->snap_thread_started) {
        cam->snap_running = false;
        pthread_join(cam->snap_thread, NULL);
        cam->snap_thread_started = false;
    }
    if (cam->preview_thread_started) {
        if (cam->preview_running) return 0;
        pthread_join(cam->preview_thread, NULL);
        cam->preview_thread_started = false;
    }

    cam->preview_running = true;
    if (pthread_create(&cam->preview_thread, NULL, preview_worker, cam) != 0) {
        cam->preview_running = false;
        return -ENOMEM;
    }
    cam->preview_thread_started = true;
    return 0;
}

static void cam_stop_preview(struct camera_device *dev) {
    MesonaCameraDevice *cam = from_hw(dev);
    ALOGI("cam_stop_preview(cam=%d)", cam->camera_id);
    if (cam->preview_thread_started) {
        cam->preview_running = false;
        pthread_join(cam->preview_thread, NULL);
        cam->preview_thread_started = false;
    }
}

static int cam_preview_enabled(struct camera_device *dev) {
    MesonaCameraDevice *cam = from_hw(dev);
    return cam->preview_running ? 1 : 0;
}

static int cam_store_meta_data_in_buffers(struct camera_device *dev, int enable) {
    return enable ? -INVALID_OPERATION : 0;
}

static int cam_start_recording(struct camera_device *dev) {
    MesonaCameraDevice *cam = from_hw(dev);
    Mutex::Autolock l(cam->state_lock);
    cam->recording_active = true;
    return 0;
}

static void cam_stop_recording(struct camera_device *dev) {
    MesonaCameraDevice *cam = from_hw(dev);
    {
        Mutex::Autolock l(cam->state_lock);
        cam->recording_active = false;
    }
    Mutex::Autolock rl(cam->rec_lock);
    for (int i = 0; i < MAX_REC_SLOTS; i++) {
        if (cam->rec_slots[i].mem) {
            cam->rec_slots[i].mem->release(cam->rec_slots[i].mem);
            cam->rec_slots[i].mem = NULL;
        }
    }
}

static int cam_recording_enabled(struct camera_device *dev) {
    MesonaCameraDevice *cam = from_hw(dev);
    Mutex::Autolock l(cam->state_lock);
    return cam->recording_active ? 1 : 0;
}

static void cam_release_recording_frame(struct camera_device *dev, const void *opaque) {
    MesonaCameraDevice *cam = from_hw(dev);
    Mutex::Autolock rl(cam->rec_lock);
    for (int i = 0; i < MAX_REC_SLOTS; i++) {
        if (cam->rec_slots[i].mem && cam->rec_slots[i].mem->data == opaque) {
            cam->rec_slots[i].mem->release(cam->rec_slots[i].mem);
            cam->rec_slots[i].mem = NULL;
            return;
        }
    }
}

static int cam_auto_focus(struct camera_device *dev) {
    MesonaCameraDevice *cam = from_hw(dev);
    if (cam->af_thread_started) {
        cam->af_running = false;
        pthread_join(cam->af_thread, NULL);
        cam->af_thread_started = false;
    }
    cam->af_running = true;
    if (pthread_create(&cam->af_thread, NULL, autofocus_worker, cam) != 0) {
        cam->af_running = false;
        return -ENOMEM;
    }
    cam->af_thread_started = true;
    return 0;
}

static int cam_cancel_auto_focus(struct camera_device *dev) {
    MesonaCameraDevice *cam = from_hw(dev);
    if (cam->af_thread_started) {
        cam->af_running = false;
        pthread_join(cam->af_thread, NULL);
        cam->af_thread_started = false;
    }
    if (cam->camera_id == 0 && cam->config_fd >= 0) {
        struct k_v4l2_control_roi ctrl;
        memset(&ctrl, 0, sizeof(ctrl));
        ctrl.id = K_V4L2_CID_AF;
        ctrl.value = K_AF_OFF;
        ioctl(cam->config_fd, K_MSM_CAM_IOCTL_SENSOR_V4L2_S_CTRL, &ctrl);
    }
    return 0;
}

static int cam_take_picture(struct camera_device *dev) {
    MesonaCameraDevice *cam = from_hw(dev);
    ALOGI("cam_take_picture(cam=%d)", cam->camera_id);
    if (cam->snap_thread_started) {
        cam->snap_running = false;
        pthread_join(cam->snap_thread, NULL);
        cam->snap_thread_started = false;
    }
    cam->snap_running = true;
    if (pthread_create(&cam->snap_thread, NULL, snapshot_worker, cam) != 0) {
        cam->snap_running = false;
        return -ENOMEM;
    }
    cam->snap_thread_started = true;
    return 0;
}

static int cam_cancel_picture(struct camera_device *dev) {
    MesonaCameraDevice *cam = from_hw(dev);
    if (cam->snap_thread_started) {
        cam->snap_running = false;
        pthread_join(cam->snap_thread, NULL);
        cam->snap_thread_started = false;
    }
    return 0;
}

static void init_default_params(MesonaCameraDevice *cam) {
    CameraParameters p;
    p.setPreviewFormat(CameraParameters::PIXEL_FORMAT_YUV420SP);
    p.set(CameraParameters::KEY_SUPPORTED_PREVIEW_FORMATS,
          CameraParameters::PIXEL_FORMAT_YUV420SP);
    p.setPictureFormat(CameraParameters::PIXEL_FORMAT_JPEG);
    p.set(CameraParameters::KEY_SUPPORTED_PICTURE_FORMATS,
          CameraParameters::PIXEL_FORMAT_JPEG);

    p.setPreviewSize(640, 480);
    p.set(CameraParameters::KEY_SUPPORTED_PREVIEW_SIZES, "640x480,320x240");
    p.setPreviewFrameRate(30);
    p.set(CameraParameters::KEY_SUPPORTED_PREVIEW_FRAME_RATES, "15,24,30");
    p.set(CameraParameters::KEY_PREVIEW_FPS_RANGE, "15000,30000");
    p.set(CameraParameters::KEY_SUPPORTED_PREVIEW_FPS_RANGE, "(15000,30000)");

    p.set(CameraParameters::KEY_VIDEO_FRAME_FORMAT,
          CameraParameters::PIXEL_FORMAT_YUV420SP);
    p.set(CameraParameters::KEY_PREFERRED_PREVIEW_SIZE_FOR_VIDEO, "640x480");
    p.set(CameraParameters::KEY_VIDEO_SIZE, "640x480");
    p.set(CameraParameters::KEY_SUPPORTED_VIDEO_SIZES, "640x480,320x240");

    p.set(CameraParameters::KEY_WHITE_BALANCE, CameraParameters::WHITE_BALANCE_AUTO);
    p.set(CameraParameters::KEY_SUPPORTED_WHITE_BALANCE,
          "auto,incandescent,fluorescent,daylight,cloudy-daylight");
    p.set(CameraParameters::KEY_ANTIBANDING, CameraParameters::ANTIBANDING_AUTO);
    p.set(CameraParameters::KEY_SUPPORTED_ANTIBANDING, "auto,50hz,60hz,off");
    p.set(CameraParameters::KEY_SCENE_MODE, CameraParameters::SCENE_MODE_AUTO);
    p.set(CameraParameters::KEY_SUPPORTED_SCENE_MODES, "auto");
    p.set(CameraParameters::KEY_EFFECT, CameraParameters::EFFECT_NONE);
    p.set(CameraParameters::KEY_SUPPORTED_EFFECTS, "none");

    p.set(CameraParameters::KEY_JPEG_QUALITY, 90);
    p.set(CameraParameters::KEY_JPEG_THUMBNAIL_WIDTH, 160);
    p.set(CameraParameters::KEY_JPEG_THUMBNAIL_HEIGHT, 120);
    p.set(CameraParameters::KEY_JPEG_THUMBNAIL_QUALITY, 85);
    p.set(CameraParameters::KEY_SUPPORTED_JPEG_THUMBNAIL_SIZES, "160x120,0x0");
    p.set(CameraParameters::KEY_ROTATION, 0);

    p.set(CameraParameters::KEY_FOCAL_LENGTH, "3.5");
    p.set(CameraParameters::KEY_HORIZONTAL_VIEW_ANGLE, "54.8");
    p.set(CameraParameters::KEY_VERTICAL_VIEW_ANGLE, "42.5");

    p.set(CameraParameters::KEY_EXPOSURE_COMPENSATION, 0);
    p.set(CameraParameters::KEY_MIN_EXPOSURE_COMPENSATION, -6);
    p.set(CameraParameters::KEY_MAX_EXPOSURE_COMPENSATION, 6);
    p.set(CameraParameters::KEY_EXPOSURE_COMPENSATION_STEP, "0.333333");

    p.set(CameraParameters::KEY_ZOOM_SUPPORTED, "false");
    p.set(CameraParameters::KEY_MAX_ZOOM, 0);
    p.set(CameraParameters::KEY_MAX_NUM_FOCUS_AREAS, 0);
    p.set(CameraParameters::KEY_MAX_NUM_METERING_AREAS, 0);
    p.set(CameraParameters::KEY_MAX_NUM_DETECTED_FACES_HW, 0);

    if (cam->camera_id == 0) {
        p.setPictureSize(1280, 960);
        p.set(CameraParameters::KEY_SUPPORTED_PICTURE_SIZES, "1280x960,640x480,320x240");
        p.set(CameraParameters::KEY_FOCUS_MODE, CameraParameters::FOCUS_MODE_AUTO);
        p.set(CameraParameters::KEY_SUPPORTED_FOCUS_MODES,
              "auto,infinity,fixed,continuous-picture,continuous-video");
        p.set(CameraParameters::KEY_FLASH_MODE, CameraParameters::FLASH_MODE_OFF);
        p.set(CameraParameters::KEY_SUPPORTED_FLASH_MODES, "off,on,auto,torch");
        cam->picture_w = 1280;
        cam->picture_h = 960;
    } else {
        p.setPictureSize(640, 480);
        p.set(CameraParameters::KEY_SUPPORTED_PICTURE_SIZES, "640x480,320x240");
        p.set(CameraParameters::KEY_FOCUS_MODE, CameraParameters::FOCUS_MODE_FIXED);
        p.set(CameraParameters::KEY_SUPPORTED_FOCUS_MODES, "fixed");
        cam->picture_w = 640;
        cam->picture_h = 480;
    }

    cam->params = p;
    cam->preview_w = 640;
    cam->preview_h = 480;
    cam->rotation = 0;
    cam->jpeg_quality = 90;
    cam->flash_mode = K_LED_MODE_OFF;
}

static bool size_supported(const char *supported_csv, int w, int h) {
    if (!supported_csv) return false;
    char target[32];
    snprintf(target, sizeof(target), "%dx%d", w, h);
    const char *p = supported_csv;
    size_t tlen = strlen(target);
    while ((p = strstr(p, target)) != NULL) {
        bool left_ok = (p == supported_csv || *(p - 1) == ',');
        bool right_ok = (p[tlen] == '\0' || p[tlen] == ',');
        if (left_ok && right_ok) return true;
        p += tlen;
    }
    return false;
}

static int cam_set_parameters(struct camera_device *dev, const char *parms) {
    MesonaCameraDevice *cam = from_hw(dev);
    CameraParameters new_params;
    new_params.unflatten(String8(parms ? parms : ""));

    int pw = 640, ph = 480;
    new_params.getPreviewSize(&pw, &ph);
    if (!size_supported("640x480,320x240", pw, ph)) {
        ALOGW("cam_set_parameters: unsupported preview size %dx%d", pw, ph);
        return -BAD_VALUE;
    }

    int pic_w = 640, pic_h = 480;
    new_params.getPictureSize(&pic_w, &pic_h);
    const char *sup_pic = (cam->camera_id == 0) ? "1280x960,640x480,320x240" : "640x480,320x240";
    if (!size_supported(sup_pic, pic_w, pic_h)) {
        ALOGW("cam_set_parameters: unsupported picture size %dx%d", pic_w, pic_h);
        return -BAD_VALUE;
    }

    int rot = new_params.getInt(CameraParameters::KEY_ROTATION);
    if (rot < 0) rot = 0;
    int qual = new_params.getInt(CameraParameters::KEY_JPEG_QUALITY);
    if (qual <= 0) qual = 90;

    int new_flash = K_LED_MODE_OFF;
    if (cam->camera_id == 0) {
        const char *fm = new_params.get(CameraParameters::KEY_FLASH_MODE);
        if (fm) {
            if (strcmp(fm, CameraParameters::FLASH_MODE_TORCH) == 0) {
                new_flash = K_LED_MODE_TORCH;
            } else if (strcmp(fm, CameraParameters::FLASH_MODE_ON) == 0) {
                new_flash = K_LED_MODE_ON;
            } else if (strcmp(fm, CameraParameters::FLASH_MODE_AUTO) == 0) {
                new_flash = K_LED_MODE_AUTO;
            }
        }
    }

    int old_flash;
    {
        Mutex::Autolock l(cam->state_lock);
        old_flash = cam->flash_mode;
        cam->params = new_params;
        cam->preview_w = pw;
        cam->preview_h = ph;
        cam->picture_w = pic_w;
        cam->picture_h = pic_h;
        cam->rotation = rot;
        cam->jpeg_quality = qual;
        cam->flash_mode = new_flash;
    }

    if (cam->camera_id == 0 && old_flash != new_flash) {
        if (new_flash == K_LED_MODE_TORCH) {
            flash_ctrl_hw(cam, K_LED_MODE_TORCH, K_LED_STATE_LOW);
        } else if (old_flash == K_LED_MODE_TORCH) {
            flash_ctrl_hw(cam, K_LED_MODE_OFF, K_LED_STATE_OFF);
        }
    }

    if (cam->camera_id == 0 && cam->config_fd >= 0) {
        const char *wb = new_params.get(CameraParameters::KEY_WHITE_BALANCE);
        if (wb) {
            int wb_val = 1; /* auto */
            if (strcmp(wb, CameraParameters::WHITE_BALANCE_INCANDESCENT) == 0) wb_val = 3;
            else if (strcmp(wb, CameraParameters::WHITE_BALANCE_FLUORESCENT) == 0) wb_val = 4;
            else if (strcmp(wb, CameraParameters::WHITE_BALANCE_DAYLIGHT) == 0) wb_val = 5;
            else if (strcmp(wb, CameraParameters::WHITE_BALANCE_CLOUDY_DAYLIGHT) == 0) wb_val = 6;
            struct k_v4l2_control_roi ctrl;
            memset(&ctrl, 0, sizeof(ctrl));
            ctrl.id = K_V4L2_CID_WB_TEMP;
            ctrl.value = wb_val;
            ioctl(cam->config_fd, K_MSM_CAM_IOCTL_SENSOR_V4L2_S_CTRL, &ctrl);
        }
        const char *ev_str = new_params.get(CameraParameters::KEY_EXPOSURE_COMPENSATION);
        if (ev_str) {
            struct k_v4l2_control_roi ctrl;
            memset(&ctrl, 0, sizeof(ctrl));
            ctrl.id = K_V4L2_CID_EXPOSURE;
            ctrl.value = atoi(ev_str);
            ioctl(cam->config_fd, K_MSM_CAM_IOCTL_SENSOR_V4L2_S_CTRL, &ctrl);
        }
    }
    return 0;
}

static char *cam_get_parameters(struct camera_device *dev) {
    MesonaCameraDevice *cam = from_hw(dev);
    Mutex::Autolock l(cam->state_lock);
    String8 flat = cam->params.flatten();
    return strdup(flat.string());
}

static void cam_put_parameters(struct camera_device *dev, char *parms) {
    free(parms);
}

static int cam_send_command(struct camera_device *dev, int32_t cmd, int32_t arg1, int32_t arg2) {
    return 0;
}

static void release_hardware(MesonaCameraDevice *cam) {
    if (cam->snap_thread_started) {
        cam->snap_running = false;
        pthread_join(cam->snap_thread, NULL);
        cam->snap_thread_started = false;
    }
    if (cam->af_thread_started) {
        cam->af_running = false;
        pthread_join(cam->af_thread, NULL);
        cam->af_thread_started = false;
    }
    if (cam->preview_thread_started) {
        cam->preview_running = false;
        pthread_join(cam->preview_thread, NULL);
        cam->preview_thread_started = false;
    }

    cam_stop_recording(&cam->base);

    {
        Mutex::Autolock l(cam->v4l2_lock);
        stop_v4l2_pipeline_locked(cam);
    }

    if (cam->flash_inited) {
        flash_ctrl_hw(cam, K_LED_MODE_OFF, K_LED_STATE_OFF);
        flash_ctrl_hw(cam, K_LED_MODE_OFF, K_LED_STATE_RELEASE);
    }

    if (cam->config_fd >= 0) {
        close(cam->config_fd);
        cam->config_fd = -1;
    }
    if (cam->video_fd >= 0) {
        close(cam->video_fd);
        cam->video_fd = -1;
    }
    if (cam->server_thread_started) {
        cam->server_running = false;
        pthread_join(cam->server_thread, NULL);
        cam->server_thread_started = false;
    }
    if (cam->server_fd >= 0) {
        close(cam->server_fd);
        cam->server_fd = -1;
    }

    cam->hardware_open = false;
}

static void cam_release(struct camera_device *dev) {
    MesonaCameraDevice *cam = from_hw(dev);
    ALOGI("cam_release(cam=%d)", cam->camera_id);
    Mutex::Autolock hl(gHalLock);
    release_hardware(cam);
    if (gActiveCamId == cam->camera_id) {
        gActiveCamId = -1;
    }
}

static int cam_dump(struct camera_device *dev, int fd) {
    MesonaCameraDevice *cam = from_hw(dev);
    char buf[256];
    snprintf(buf, sizeof(buf),
             "Mesona CameraHAL id=%d streaming=%d (%dx%d)\n",
             cam->camera_id, cam->v4l2_streaming ? 1 : 0,
             cam->preview_w, cam->preview_h);
    write(fd, buf, strlen(buf));
    return 0;
}

static int cam_device_close(hw_device_t *device) {
    MesonaCameraDevice *cam = (MesonaCameraDevice *)device;
    if (!cam) return -EINVAL;

    ALOGI("cam_device_close(cam=%d)", cam->camera_id);
    {
        Mutex::Autolock hl(gHalLock);
        release_hardware(cam);
        if (gActiveCamId == cam->camera_id) {
            gActiveCamId = -1;
        }
    }

    free(cam->cached_frame);
    cam->cached_frame = NULL;
    free(cam->base.ops);
    delete cam;
    return 0;
}

/* ========================================================================= */
/* camera_module_t open & info entry points                                  */
/* ========================================================================= */

static int open_hardware(MesonaCameraDevice *cam) {
    cam->server_fd = open("/dev/video100", O_RDWR);
    if (cam->server_fd < 0) {
        ALOGE("open_hardware: open(/dev/video100) failed: %s (%d)", strerror(errno), errno);
        return -errno;
    }

    cam->server_running = true;
    if (pthread_create(&cam->server_thread, NULL, server_event_worker, cam) != 0) {
        close(cam->server_fd);
        cam->server_fd = -1;
        cam->server_running = false;
        return -ENOMEM;
    }
    cam->server_thread_started = true;
    usleep(20000);

    const char *vnode = (cam->camera_id == 0) ? "/dev/video0" : "/dev/video2";
    cam->video_fd = open(vnode, O_RDWR | O_NONBLOCK);
    if (cam->video_fd < 0) {
        ALOGE("open_hardware: open(%s) failed: %s (%d)", vnode, strerror(errno), errno);
        release_hardware(cam);
        return -errno;
    }

    cam->config_fd = open("/dev/msm_camera/config0", O_RDWR);
    if (cam->config_fd < 0) {
        ALOGE("open_hardware: open(/dev/msm_camera/config0) failed: %s (%d)", strerror(errno), errno);
        release_hardware(cam);
        return -errno;
    }

    uint8_t init_buf[512];
    memset(init_buf, 0, sizeof(init_buf));
    uint32_t *u = (uint32_t *)init_buf;
    u[0] = K_CFG_SENSOR_INIT;
    u[1] = 0;
    u[2] = (cam->camera_id == 0) ? 1u : 0u;
    int init_rc = ioctl(cam->config_fd, K_MSM_CAM_IOCTL_SENSOR_IO_CFG, init_buf);
    ALOGI("open_hardware: CFG_SENSOR_INIT(cam=%d, vnode=%s) -> rc=%d (errno=%d)",
          cam->camera_id, vnode, init_rc, errno);
    if (init_rc < 0) {
        int err = -errno;
        release_hardware(cam);
        return err;
    }

    cam->hardware_open = true;
    return 0;
}

static int cam_device_open(const hw_module_t *module, const char *name, hw_device_t **device) {
    if (!name || !device) return -EINVAL;
    int id = atoi(name);
    if (id < 0 || id > 1) {
        ALOGE("cam_device_open: invalid id %d", id);
        return -EINVAL;
    }

    Mutex::Autolock hl(gHalLock);
    if (gActiveCamId >= 0) {
        ALOGE("cam_device_open: camera %d still active while opening %d", gActiveCamId, id);
        return -EBUSY;
    }

    MesonaCameraDevice *cam = new MesonaCameraDevice();
    camera_device_ops_t *ops = (camera_device_ops_t *)calloc(1, sizeof(camera_device_ops_t));
    if (!cam || !ops) {
        free(ops);
        delete cam;
        return -ENOMEM;
    }

    cam->camera_id = id;
    cam->server_fd = -1;
    cam->video_fd = -1;
    cam->config_fd = -1;
    cam->hardware_open = false;
    cam->flash_inited = false;
    cam->server_running = false;
    cam->server_thread_started = false;
    cam->preview_running = false;
    cam->preview_thread_started = false;
    cam->af_running = false;
    cam->af_thread_started = false;
    cam->snap_running = false;
    cam->snap_thread_started = false;
    cam->window = NULL;
    cam->window_configured = false;
    cam->win_w = 0;
    cam->win_h = 0;
    cam->notify_cb = NULL;
    cam->data_cb = NULL;
    cam->data_cb_ts = NULL;
    cam->request_mem = NULL;
    cam->cb_cookie = NULL;
    cam->msg_enabled = 0;
    cam->recording_active = false;
    memset(cam->rec_slots, 0, sizeof(cam->rec_slots));
    cam->v4l2_streaming = false;
    memset(&cam->ion_pool, 0, sizeof(cam->ion_pool));
    cam->ion_pool.ion_fd = -1;
    cam->ion_pool.share_fd = -1;
    cam->cached_frame = NULL;
    cam->cached_frame_cap = 0;
    cam->cached_w = 0;
    cam->cached_h = 0;
    cam->has_cached_frame = false;

    init_default_params(cam);

    int rc = open_hardware(cam);
    if (rc < 0) {
        free(ops);
        delete cam;
        return rc;
    }

    memset(&cam->base, 0, sizeof(cam->base));
    cam->base.common.tag = HARDWARE_DEVICE_TAG;
    cam->base.common.version = CAMERA_DEVICE_API_VERSION_1_0;
    cam->base.common.module = (hw_module_t *)module;
    cam->base.common.close = cam_device_close;
    cam->base.ops = ops;
    cam->base.priv = cam;

    ops->set_preview_window = cam_set_preview_window;
    ops->set_callbacks = cam_set_callbacks;
    ops->enable_msg_type = cam_enable_msg_type;
    ops->disable_msg_type = cam_disable_msg_type;
    ops->msg_type_enabled = cam_msg_type_enabled;
    ops->start_preview = cam_start_preview;
    ops->stop_preview = cam_stop_preview;
    ops->preview_enabled = cam_preview_enabled;
    ops->store_meta_data_in_buffers = cam_store_meta_data_in_buffers;
    ops->start_recording = cam_start_recording;
    ops->stop_recording = cam_stop_recording;
    ops->recording_enabled = cam_recording_enabled;
    ops->release_recording_frame = cam_release_recording_frame;
    ops->auto_focus = cam_auto_focus;
    ops->cancel_auto_focus = cam_cancel_auto_focus;
    ops->take_picture = cam_take_picture;
    ops->cancel_picture = cam_cancel_picture;
    ops->set_parameters = cam_set_parameters;
    ops->get_parameters = cam_get_parameters;
    ops->put_parameters = cam_put_parameters;
    ops->send_command = cam_send_command;
    ops->release = cam_release;
    ops->dump = cam_dump;

    gActiveCamId = id;
    *device = &cam->base.common;
    ALOGI("cam_device_open: camera %d opened cleanly", id);
    return 0;
}

static int cam_get_number_of_cameras(void) {
    return 2;
}

static int cam_get_camera_info(int camera_id, struct camera_info *info) {
    if (!info) return -EINVAL;
    memset(info, 0, sizeof(*info));
    if (camera_id == 0) {
        info->facing = CAMERA_FACING_BACK;
        info->orientation = 90;
    } else if (camera_id == 1) {
        info->facing = CAMERA_FACING_FRONT;
        info->orientation = 270;
    } else {
        return -EINVAL;
    }
    info->device_version = CAMERA_DEVICE_API_VERSION_1_0;
    info->static_camera_characteristics = NULL;
    return 0;
}

static struct hw_module_methods_t gCamModuleMethods = {
    cam_device_open
};

camera_module_t HAL_MODULE_INFO_SYM = {
    {
        HARDWARE_MODULE_TAG,
        CAMERA_MODULE_API_VERSION_1_0,
        HARDWARE_HAL_API_VERSION,
        CAMERA_HARDWARE_MODULE_ID,
        "Sony Xperia Miro V4L2/ION Camera HAL",
        "CM12.1 mesona",
        &gCamModuleMethods,
        NULL,
        {0}
    },
    cam_get_number_of_cameras,
    cam_get_camera_info,
    NULL,
    NULL
};
