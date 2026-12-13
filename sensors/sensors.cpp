/*
 * Copyright (C) 2026 CyanogenMod Project (Sony Xperia Miro - mesona)
 * Open-source Lollipop Sensors HAL for BMA250, QPDSS702, and AKM8975
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 */

#define LOG_TAG "sensors.msm7x27a"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <linux/input.h>
#include <cutils/log.h>
#include <hardware/hardware.h>
#include <hardware/sensors.h>

#ifndef GRAVITY_EARTH
#define GRAVITY_EARTH 9.80665f
#endif

#define HANDLE_ACCEL 0
#define HANDLE_MAG   1
#define HANDLE_PROX  2
#define NUM_SENSORS  3

#define AKM_SYSFS_DIR "/sys/class/compass/akm8975"
#define ACCEL_SCALE   (GRAVITY_EARTH / 256.0f)
#define MAG_SCALE_UT  0.3f

static const struct sensor_t sSensorList[NUM_SENSORS] = {
    {
        .name = "BMA250 3-axis Accelerometer",
        .vendor = "Bosch Sensortec",
        .version = 1,
        .handle = HANDLE_ACCEL,
        .type = SENSOR_TYPE_ACCELEROMETER,
        .maxRange = 2.0f * GRAVITY_EARTH,
        .resolution = ACCEL_SCALE,
        .power = 0.13f,
        .minDelay = 10000,
        .fifoReservedEventCount = 0,
        .fifoMaxEventCount = 0,
        .stringType = SENSOR_STRING_TYPE_ACCELEROMETER,
        .requiredPermission = "",
        .maxDelay = 200000,
        .flags = SENSOR_FLAG_CONTINUOUS_MODE,
        .reserved = { 0, 0 }
    },
    {
        .name = "AKM8975 3-axis Magnetic Field",
        .vendor = "Asahi Kasei Microdevices",
        .version = 1,
        .handle = HANDLE_MAG,
        .type = SENSOR_TYPE_MAGNETIC_FIELD,
        .maxRange = 1228.8f,
        .resolution = 0.3f,
        .power = 0.35f,
        .minDelay = 20000,
        .fifoReservedEventCount = 0,
        .fifoMaxEventCount = 0,
        .stringType = SENSOR_STRING_TYPE_MAGNETIC_FIELD,
        .requiredPermission = "",
        .maxDelay = 200000,
        .flags = SENSOR_FLAG_CONTINUOUS_MODE,
        .reserved = { 0, 0 }
    },
    {
        .name = "QPDSS702 Proximity Sensor",
        .vendor = "Alps / FIH",
        .version = 1,
        .handle = HANDLE_PROX,
        .type = SENSOR_TYPE_PROXIMITY,
        .maxRange = 5.0f,
        .resolution = 5.0f,
        .power = 0.75f,
        .minDelay = 0,
        .fifoReservedEventCount = 0,
        .fifoMaxEventCount = 0,
        .stringType = SENSOR_STRING_TYPE_PROXIMITY,
        .requiredPermission = "",
        .maxDelay = 0,
        .flags = SENSOR_FLAG_ON_CHANGE_MODE | SENSOR_FLAG_WAKE_UP,
        .reserved = { 0, 0 }
    }
};

struct sensors_ctx_t {
    sensors_poll_device_1_t device;
    pthread_mutex_t lock;

    int wake_pipe[2];

    // Input paths discovered at runtime
    char accel_sysfs[128];
    char accel_dev[64];
    int accel_fd;
    bool accel_enabled;
    int64_t accel_delay_ns;
    int32_t accel_raw[3];
    bool accel_dirty;

    char prox_sysfs[128];
    char prox_dev[64];
    int prox_fd;
    bool prox_enabled;
    float prox_val;
    bool prox_pending;
    bool prox_ev_seen;

    // AKM8975 magnetometer via sysfs
    bool mag_present;
    bool mag_enabled;
    int64_t mag_delay_ns;
    int64_t mag_next_ns;
    int64_t mag_ready_ns;
    bool mag_measuring;
    float mag_adj[3];

    // Pending flush meta events
    int flush_pending[NUM_SENSORS];
};

static int64_t get_boottime_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void wake_poll(sensors_ctx_t *ctx) {
    char c = 1;
    if (ctx->wake_pipe[1] >= 0) {
        TEMP_FAILURE_RETRY(write(ctx->wake_pipe[1], &c, 1));
    }
}

static int write_sysfs_str(const char *path, const char *val, size_t len) {
    int fd = open(path, O_WRONLY);
    if (fd < 0) {
        ALOGE("Failed to open %s for write: %s", path, strerror(errno));
        return -errno;
    }
    ssize_t wr = write(fd, val, len);
    int err = (wr < 0) ? -errno : 0;
    close(fd);
    return err;
}

static int write_sysfs_int(const char *dir, const char *attr, int val) {
    char path[192], buf[32];
    snprintf(path, sizeof(path), "%s/%s", dir, attr);
    int n = snprintf(buf, sizeof(buf), "%d\n", val);
    return write_sysfs_str(path, buf, (size_t)n);
}

static int read_sysfs_str(const char *path, char *buf, size_t size) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -errno;
    ssize_t n = read(fd, buf, size - 1);
    int err = (n < 0) ? -errno : 0;
    close(fd);
    if (n >= 0) {
        buf[n] = '\0';
        return (int)n;
    }
    return err;
}

static void discover_input_devices(sensors_ctx_t *ctx) {
    for (int i = 0; i < 16; i++) {
        char name_path[128], name_buf[64];
        snprintf(name_path, sizeof(name_path), "/sys/class/input/input%d/name", i);
        if (read_sysfs_str(name_path, name_buf, sizeof(name_buf)) <= 0) {
            continue;
        }
        char *nl = strchr(name_buf, '\n');
        if (nl) *nl = '\0';

        // Locate matching eventN child inside /sys/class/input/input%d
        char ev_name[32] = {0};
        char dir_path[128];
        snprintf(dir_path, sizeof(dir_path), "/sys/class/input/input%d", i);
        DIR *d = opendir(dir_path);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                if (strncmp(de->d_name, "event", 5) == 0) {
                    snprintf(ev_name, sizeof(ev_name), "/dev/input/%s", de->d_name);
                    break;
                }
            }
            closedir(d);
        }
        if (ev_name[0] == '\0') {
            snprintf(ev_name, sizeof(ev_name), "/dev/input/event%d", i);
        }

        if (strcmp(name_buf, "accelerometer") == 0) {
            snprintf(ctx->accel_sysfs, sizeof(ctx->accel_sysfs), "%s", dir_path);
            snprintf(ctx->accel_dev, sizeof(ctx->accel_dev), "%s", ev_name);
            ALOGI("Found accelerometer: %s -> %s", ctx->accel_sysfs, ctx->accel_dev);
        } else if (strcmp(name_buf, "proximity") == 0) {
            snprintf(ctx->prox_sysfs, sizeof(ctx->prox_sysfs), "%s", dir_path);
            snprintf(ctx->prox_dev, sizeof(ctx->prox_dev), "%s", ev_name);
            ALOGI("Found proximity: %s -> %s", ctx->prox_sysfs, ctx->prox_dev);
        }
    }
}

static void init_akm_asa(sensors_ctx_t *ctx) {
    char buf[64];
    ctx->mag_adj[0] = ctx->mag_adj[1] = ctx->mag_adj[2] = 1.0f;
    if (access(AKM_SYSFS_DIR "/mode", F_OK) == 0 &&
        access(AKM_SYSFS_DIR "/bdata", F_OK) == 0) {
        ctx->mag_present = true;
        if (read_sysfs_str(AKM_SYSFS_DIR "/asa", buf, sizeof(buf)) > 0) {
            unsigned int a0 = 128, a1 = 128, a2 = 128;
            if (sscanf(buf, "0x%x,0x%x,0x%x", &a0, &a1, &a2) == 3) {
                ctx->mag_adj[0] = (((float)a0 - 128.0f) * 0.5f) / 128.0f + 1.0f;
                ctx->mag_adj[1] = (((float)a1 - 128.0f) * 0.5f) / 128.0f + 1.0f;
                ctx->mag_adj[2] = (((float)a2 - 128.0f) * 0.5f) / 128.0f + 1.0f;
                ALOGI("AKM8975 ASA=(0x%02X,0x%02X,0x%02X) adj=(%.3f,%.3f,%.3f)",
                      a0, a1, a2, ctx->mag_adj[0], ctx->mag_adj[1], ctx->mag_adj[2]);
            }
        }
    }
}

static int hal_activate(struct sensors_poll_device_t *dev, int handle, int enabled) {
    sensors_ctx_t *ctx = (sensors_ctx_t *)dev;
    bool en = (enabled != 0);
    int ret = 0;

    if (handle < 0 || handle >= NUM_SENSORS) return -EINVAL;

    pthread_mutex_lock(&ctx->lock);
    if (handle == HANDLE_ACCEL) {
        if (ctx->accel_sysfs[0] == '\0') {
            pthread_mutex_unlock(&ctx->lock);
            return -ENODEV;
        }
        if (en != ctx->accel_enabled) {
            ret = write_sysfs_int(ctx->accel_sysfs, "enable", en ? 1 : 0);
            if (ret == 0) {
                ctx->accel_enabled = en;
                if (en && ctx->accel_fd < 0) {
                    ctx->accel_fd = open(ctx->accel_dev, O_RDONLY | O_NONBLOCK);
                } else if (!en && ctx->accel_fd >= 0) {
                    close(ctx->accel_fd);
                    ctx->accel_fd = -1;
                }
            }
        }
    } else if (handle == HANDLE_PROX) {
        if (ctx->prox_sysfs[0] == '\0') {
            pthread_mutex_unlock(&ctx->lock);
            return -ENODEV;
        }
        if (en != ctx->prox_enabled) {
            ret = write_sysfs_int(ctx->prox_sysfs, "enable", en ? 1 : 0);
            if (ret == 0) {
                ctx->prox_enabled = en;
                if (en) {
                    if (ctx->prox_fd < 0) {
                        ctx->prox_fd = open(ctx->prox_dev, O_RDONLY | O_NONBLOCK);
                    }
                    char vbuf[16];
                    int v = 1;
                    char vpath[192];
                    snprintf(vpath, sizeof(vpath), "%s/value", ctx->prox_sysfs);
                    if (read_sysfs_str(vpath, vbuf, sizeof(vbuf)) > 0) {
                        v = atoi(vbuf);
                    }
                    ctx->prox_val = (v == 0) ? 0.0f : 5.0f;
                    ctx->prox_pending = true;
                } else if (ctx->prox_fd >= 0) {
                    close(ctx->prox_fd);
                    ctx->prox_fd = -1;
                }
            }
        }
    } else if (handle == HANDLE_MAG) {
        if (!ctx->mag_present) {
            pthread_mutex_unlock(&ctx->lock);
            return -ENODEV;
        }
        ctx->mag_enabled = en;
        if (en) {
            ctx->mag_next_ns = 0;
            ctx->mag_measuring = false;
        } else {
            ctx->mag_measuring = false;
        }
    }
    pthread_mutex_unlock(&ctx->lock);
    wake_poll(ctx);
    return ret;
}

static int hal_setDelay(struct sensors_poll_device_t *dev, int handle, int64_t ns) {
    sensors_ctx_t *ctx = (sensors_ctx_t *)dev;
    int ret = 0;

    if (handle < 0 || handle >= NUM_SENSORS) return -EINVAL;

    pthread_mutex_lock(&ctx->lock);
    if (handle == HANDLE_ACCEL) {
        if (ns < 10000000LL) ns = 10000000LL;
        ctx->accel_delay_ns = ns;
        if (ctx->accel_sysfs[0] != '\0') {
            int ms = (int)(ns / 1000000LL);
            if (ms < 10) ms = 10;
            ret = write_sysfs_int(ctx->accel_sysfs, "delay", ms);
        }
    } else if (handle == HANDLE_MAG) {
        if (ns < 20000000LL) ns = 20000000LL;
        ctx->mag_delay_ns = ns;
    } else if (handle == HANDLE_PROX) {
        int ms = (int)(ns / 1000000LL);
        if (ms < 50) ms = 50;
        if (ms > 500) ms = 500;
        if (ctx->prox_sysfs[0] != '\0') {
            write_sysfs_int(ctx->prox_sysfs, "delay", ms);
        }
    }
    pthread_mutex_unlock(&ctx->lock);
    wake_poll(ctx);
    return ret;
}

static int hal_batch(struct sensors_poll_device_1 *dev, int handle,
                     int flags, int64_t sampling_period_ns,
                     int64_t max_report_latency_ns) {
    (void)flags;
    (void)max_report_latency_ns;
    return hal_setDelay(&dev->v0, handle, sampling_period_ns);
}

static int hal_flush(struct sensors_poll_device_1 *dev, int handle) {
    sensors_ctx_t *ctx = (sensors_ctx_t *)dev;
    if (handle < 0 || handle >= NUM_SENSORS) return -EINVAL;

    pthread_mutex_lock(&ctx->lock);
    bool active = (handle == HANDLE_ACCEL && ctx->accel_enabled) ||
                  (handle == HANDLE_MAG && ctx->mag_enabled) ||
                  (handle == HANDLE_PROX && ctx->prox_enabled);
    if (!active) {
        pthread_mutex_unlock(&ctx->lock);
        return -EINVAL;
    }
    ctx->flush_pending[handle]++;
    pthread_mutex_unlock(&ctx->lock);
    wake_poll(ctx);
    return 0;
}

static void drain_input_accel(sensors_ctx_t *ctx, sensors_event_t *data, int count, int *emitted) {
    struct input_event ev;
    while (*emitted < count && read(ctx->accel_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
        if (ev.type == EV_ABS) {
            if (ev.code == ABS_X) {
                ctx->accel_raw[0] = ev.value;
                ctx->accel_dirty = true;
            } else if (ev.code == ABS_Y) {
                ctx->accel_raw[1] = ev.value;
                ctx->accel_dirty = true;
            } else if (ev.code == ABS_Z) {
                ctx->accel_raw[2] = ev.value;
                ctx->accel_dirty = true;
            }
        } else if (ev.type == EV_SYN && ev.code == SYN_REPORT && ctx->accel_dirty) {
            sensors_event_t *e = &data[(*emitted)++];
            memset(e, 0, sizeof(*e));
            e->version = sizeof(sensors_event_t);
            e->sensor = HANDLE_ACCEL;
            e->type = SENSOR_TYPE_ACCELEROMETER;
            e->timestamp = get_boottime_ns();
            e->acceleration.x = (float)ctx->accel_raw[0] * ACCEL_SCALE;
            e->acceleration.y = (float)ctx->accel_raw[1] * ACCEL_SCALE;
            e->acceleration.z = (float)ctx->accel_raw[2] * ACCEL_SCALE;
            e->acceleration.status = SENSOR_STATUS_ACCURACY_HIGH;
            ctx->accel_dirty = false;
        }
    }
}

static void drain_input_prox(sensors_ctx_t *ctx, sensors_event_t *data, int count, int *emitted) {
    struct input_event ev;
    while (*emitted < count && read(ctx->prox_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
        if (ev.type == EV_ABS && (ev.code == ABS_X || ev.code == ABS_DISTANCE)) {
            ctx->prox_val = (ev.value == 0) ? 0.0f : 5.0f;
            ctx->prox_ev_seen = true;
        } else if (ev.type == EV_SYN && ev.code == SYN_REPORT && ctx->prox_ev_seen) {
            sensors_event_t *e = &data[(*emitted)++];
            memset(e, 0, sizeof(*e));
            e->version = sizeof(sensors_event_t);
            e->sensor = HANDLE_PROX;
            e->type = SENSOR_TYPE_PROXIMITY;
            e->timestamp = get_boottime_ns();
            e->distance = ctx->prox_val;
            ctx->prox_ev_seen = false;
        }
    }
}

static void service_akm(sensors_ctx_t *ctx, sensors_event_t *data, int count, int *emitted, int *timeout_ms) {
    if (!ctx->mag_enabled || !ctx->mag_present || *emitted >= count) {
        return;
    }
    int64_t now = get_boottime_ns();

    if (!ctx->mag_measuring) {
        if (now >= ctx->mag_next_ns) {
            // Note: akm8975_mode_store returns 1 (single byte consumed), so write 1 byte without '\n'
            if (write_sysfs_str(AKM_SYSFS_DIR "/mode", "1", 1) == 1 ||
                write_sysfs_str(AKM_SYSFS_DIR "/mode", "1", 1) == 0) {
                // write_sysfs_str returns 0 on wr >= 0
            }
            ctx->mag_measuring = true;
            ctx->mag_ready_ns = now + 12000000LL;
        }
    }

    if (ctx->mag_measuring) {
        now = get_boottime_ns();
        if (now >= ctx->mag_ready_ns) {
            char buf[64];
            if (read_sysfs_str(AKM_SYSFS_DIR "/bdata", buf, sizeof(buf)) > 0) {
                unsigned int b[8];
                if (sscanf(buf, "0x%x,0x%x,0x%x,0x%x,0x%x,0x%x,0x%x,0x%x",
                           &b[0], &b[1], &b[2], &b[3], &b[4], &b[5], &b[6], &b[7]) == 8) {
                    if ((b[0] & 0x01) && !(b[7] & 0x0C)) {
                        int16_t raw_x = (int16_t)((b[2] << 8) | b[1]);
                        int16_t raw_y = (int16_t)((b[4] << 8) | b[3]);
                        int16_t raw_z = (int16_t)((b[6] << 8) | b[5]);
                        sensors_event_t *e = &data[(*emitted)++];
                        memset(e, 0, sizeof(*e));
                        e->version = sizeof(sensors_event_t);
                        e->sensor = HANDLE_MAG;
                        e->type = SENSOR_TYPE_MAGNETIC_FIELD;
                        e->timestamp = now;
                        e->magnetic.x = (float)raw_x * ctx->mag_adj[0] * MAG_SCALE_UT;
                        e->magnetic.y = (float)raw_y * ctx->mag_adj[1] * MAG_SCALE_UT;
                        e->magnetic.z = (float)raw_z * ctx->mag_adj[2] * MAG_SCALE_UT;
                        e->magnetic.status = SENSOR_STATUS_ACCURACY_MEDIUM;
                    }
                }
            }
            ctx->mag_measuring = false;
            ctx->mag_next_ns = now + ctx->mag_delay_ns;
        }
    }

    if (ctx->mag_measuring) {
        int rem_ms = (int)((ctx->mag_ready_ns - get_boottime_ns() + 999999LL) / 1000000LL);
        if (rem_ms < 2) rem_ms = 2;
        if (*timeout_ms < 0 || rem_ms < *timeout_ms) *timeout_ms = rem_ms;
    } else if (ctx->mag_enabled) {
        int rem_ms = (int)((ctx->mag_next_ns - get_boottime_ns() + 999999LL) / 1000000LL);
        if (rem_ms < 2) rem_ms = 2;
        if (*timeout_ms < 0 || rem_ms < *timeout_ms) *timeout_ms = rem_ms;
    }
}

static int hal_poll(struct sensors_poll_device_t *dev, sensors_event_t *data, int count) {
    sensors_ctx_t *ctx = (sensors_ctx_t *)dev;
    int emitted = 0;

    if (count <= 0) return 0;

    while (emitted == 0) {
        struct pollfd fds[3];
        int nfds = 0;
        int accel_idx = -1, prox_idx = -1, wake_idx = -1;
        int timeout_ms = -1;

        pthread_mutex_lock(&ctx->lock);

        for (int h = 0; h < NUM_SENSORS && emitted < count; h++) {
            while (ctx->flush_pending[h] > 0 && emitted < count) {
                sensors_event_t *e = &data[emitted++];
                memset(e, 0, sizeof(*e));
                e->version = META_DATA_VERSION;
                e->sensor = 0;
                e->type = SENSOR_TYPE_META_DATA;
                e->meta_data.what = META_DATA_FLUSH_COMPLETE;
                e->meta_data.sensor = h;
                ctx->flush_pending[h]--;
            }
        }

        if (ctx->prox_pending && emitted < count) {
            sensors_event_t *e = &data[emitted++];
            memset(e, 0, sizeof(*e));
            e->version = sizeof(sensors_event_t);
            e->sensor = HANDLE_PROX;
            e->type = SENSOR_TYPE_PROXIMITY;
            e->timestamp = get_boottime_ns();
            e->distance = ctx->prox_val;
            ctx->prox_pending = false;
        }

        service_akm(ctx, data, count, &emitted, &timeout_ms);

        if (emitted > 0) {
            pthread_mutex_unlock(&ctx->lock);
            break;
        }

        if (ctx->accel_enabled && ctx->accel_fd >= 0) {
            accel_idx = nfds;
            fds[nfds].fd = ctx->accel_fd;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }
        if (ctx->prox_enabled && ctx->prox_fd >= 0) {
            prox_idx = nfds;
            fds[nfds].fd = ctx->prox_fd;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }
        wake_idx = nfds;
        fds[nfds].fd = ctx->wake_pipe[0];
        fds[nfds].events = POLLIN;
        fds[nfds].revents = 0;
        nfds++;

        pthread_mutex_unlock(&ctx->lock);

        int pr = TEMP_FAILURE_RETRY(poll(fds, nfds, timeout_ms));
        if (pr < 0) {
            ALOGE("poll() failed: %s", strerror(errno));
            return -errno;
        }

        pthread_mutex_lock(&ctx->lock);
        if (wake_idx >= 0 && (fds[wake_idx].revents & POLLIN)) {
            char drain[32];
            while (read(ctx->wake_pipe[0], drain, sizeof(drain)) > 0) {}
        }
        if (accel_idx >= 0 && (fds[accel_idx].revents & POLLIN) && ctx->accel_fd >= 0) {
            drain_input_accel(ctx, data, count, &emitted);
        }
        if (prox_idx >= 0 && (fds[prox_idx].revents & POLLIN) && ctx->prox_fd >= 0) {
            drain_input_prox(ctx, data, count, &emitted);
        }
        service_akm(ctx, data, count, &emitted, &timeout_ms);
        pthread_mutex_unlock(&ctx->lock);
    }

    return emitted;
}

static int hal_close(struct hw_device_t *dev) {
    sensors_ctx_t *ctx = (sensors_ctx_t *)dev;
    if (ctx) {
        if (ctx->accel_fd >= 0) close(ctx->accel_fd);
        if (ctx->prox_fd >= 0) close(ctx->prox_fd);
        if (ctx->wake_pipe[0] >= 0) close(ctx->wake_pipe[0]);
        if (ctx->wake_pipe[1] >= 0) close(ctx->wake_pipe[1]);
        pthread_mutex_destroy(&ctx->lock);
        free(ctx);
    }
    return 0;
}

static int open_sensors(const struct hw_module_t *module, const char *name,
                        struct hw_device_t **device) {
    if (strcmp(name, SENSORS_HARDWARE_POLL) != 0) {
        return -EINVAL;
    }

    sensors_ctx_t *ctx = (sensors_ctx_t *)calloc(1, sizeof(sensors_ctx_t));
    if (!ctx) return -ENOMEM;

    pthread_mutex_init(&ctx->lock, NULL);
    ctx->accel_fd = -1;
    ctx->prox_fd = -1;
    ctx->wake_pipe[0] = ctx->wake_pipe[1] = -1;
    ctx->accel_delay_ns = 66000000LL;
    ctx->mag_delay_ns = 66000000LL;

    if (pipe(ctx->wake_pipe) == 0) {
        fcntl(ctx->wake_pipe[0], F_SETFL, O_NONBLOCK);
        fcntl(ctx->wake_pipe[1], F_SETFL, O_NONBLOCK);
    }

    discover_input_devices(ctx);
    init_akm_asa(ctx);

    ctx->device.common.tag = HARDWARE_DEVICE_TAG;
    ctx->device.common.version = SENSORS_DEVICE_API_VERSION_1_3;
    ctx->device.common.module = (struct hw_module_t *)module;
    ctx->device.common.close = hal_close;
    ctx->device.activate = hal_activate;
    ctx->device.setDelay = hal_setDelay;
    ctx->device.poll = hal_poll;
    ctx->device.batch = hal_batch;
    ctx->device.flush = hal_flush;

    *device = &ctx->device.common;
    return 0;
}

static int get_sensors_list(struct sensors_module_t *module,
                            struct sensor_t const **list) {
    (void)module;
    *list = sSensorList;
    return NUM_SENSORS;
}

static struct hw_module_methods_t sensors_module_methods = {
    .open = open_sensors,
};

struct sensors_module_t HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = SENSORS_MODULE_API_VERSION_0_1,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = SENSORS_HARDWARE_MODULE_ID,
        .name = "Sony Xperia Miro Sensors HAL",
        .author = "CM12.1 Mesona Port",
        .methods = &sensors_module_methods,
        .dso = NULL,
        .reserved = { 0 },
    },
    .get_sensors_list = get_sensors_list,
};