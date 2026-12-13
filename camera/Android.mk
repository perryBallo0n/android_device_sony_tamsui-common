LOCAL_PATH := $(call my-dir)

include $(CLEAR_VARS)

LOCAL_SRC_FILES := \
    CameraHAL.cpp

LOCAL_SHARED_LIBRARIES := \
    liblog \
    libcutils \
    libutils \
    libui \
    libhardware \
    libcamera_client \
    libjpeg

LOCAL_C_INCLUDES += \
    external/jpeg \
    frameworks/av/include \
    hardware/libhardware/include \
    system/media/camera/include

LOCAL_CFLAGS += -Wno-unused-parameter -Wno-missing-field-initializers

LOCAL_MODULE_PATH := $(TARGET_OUT_SHARED_LIBRARIES)/hw
LOCAL_MODULE := camera.msm7x27a
LOCAL_MODULE_TAGS := optional

include $(BUILD_SHARED_LIBRARY)