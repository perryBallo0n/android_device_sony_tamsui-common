LOCAL_PATH := $(call my-dir)

include $(CLEAR_VARS)

LOCAL_SRC_FILES := vibrator_hal.c
LOCAL_C_INCLUDES += $(TARGET_OUT_HEADERS)
LOCAL_SHARED_LIBRARIES := liblog libcutils
LOCAL_MODULE := vibrator.msm7x27a
LOCAL_MODULE_RELATIVE_PATH := hw
LOCAL_MODULE_TAGS := optional

include $(BUILD_SHARED_LIBRARY)
