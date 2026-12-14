# Init & ueventd
PRODUCT_COPY_FILES += \
    device/sony/tamsui-common/config/init.sony.rc:root/init.sony.rc \
    device/sony/tamsui-common/config/ueventd.sony.rc:root/ueventd.sony.rc \
    device/sony/tamsui-common/config/init.recovery.sony.rc:root/init.recovery.sony.rc

$(call inherit-product, $(SRC_TARGET_DIR)/product/languages_full.mk)

DEVICE_PACKAGE_OVERLAYS += device/sony/tamsui-common/overlay

# Permissions
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.camera.flash-autofocus.xml:system/etc/permissions/android.hardware.camera.flash-autofocus.xml \
    frameworks/native/data/etc/android.hardware.camera.front.xml:system/etc/permissions/android.hardware.camera.front.xml \
    frameworks/native/data/etc/android.hardware.location.gps.xml:system/etc/permissions/android.hardware.location.gps.xml \
    frameworks/native/data/etc/android.hardware.sensor.accelerometer.xml:system/etc/permissions/android.hardware.sensor.accelerometer.xml \
    frameworks/native/data/etc/android.hardware.sensor.compass.xml:system/etc/permissions/android.hardware.sensor.compass.xml \
    frameworks/native/data/etc/android.hardware.sensor.light.xml:system/etc/permissions/android.hardware.sensor.light.xml \
    frameworks/native/data/etc/android.hardware.sensor.proximity.xml:system/etc/permissions/android.hardware.sensor.proximity.xml \
    frameworks/native/data/etc/android.hardware.touchscreen.multitouch.distinct.xml:system/etc/permissions/android.hardware.touchscreen.multitouch.distinct.xml \
    frameworks/native/data/etc/android.hardware.touchscreen.multitouch.distinct.xml:system/etc/permissions/android.hardware.touchscreen.multitouch.jazzhand.xml \
    frameworks/native/data/etc/android.hardware.usb.accessory.xml:system/etc/permissions/android.hardware.usb.accessory.xml \
    frameworks/native/data/etc/android.hardware.wifi.direct.xml:system/etc/permissions/android.hardware.wifi.direct.xml \
    frameworks/native/data/etc/android.hardware.wifi.xml:system/etc/permissions/android.hardware.wifi.xml \
    frameworks/native/data/etc/handheld_core_hardware.xml:system/etc/permissions/handheld_core_hardware.xml

# GSM fix
PRODUCT_COPY_FILES += \
	device/sony/tamsui-common/prebuilt/sbin/rmt_storage:root/sbin/rmt_storage	\
	device/sony/tamsui-common/prebuilt/sbin/tad:root/sbin/tad	\
	device/sony/tamsui-common/prebuilt/sbin/ta_rmt_service:root/sbin/ta_rmt_service	\
	device/sony/tamsui-common/prebuilt/sbin/wait4tad:root/sbin/wait4tad	

# Adreno 200 GPU prebuilt blobs   
PRODUCT_COPY_FILES += \
	device/sony/tamsui-common/prebuilt/etc/firmware/a225p5_pm4.fw:system/etc/firmware/a225p5_pm4.fw	\
	device/sony/tamsui-common/prebuilt/etc/firmware/a225_pfp.fw:system/etc/firmware/a225_pfp.fw	\
	device/sony/tamsui-common/prebuilt/etc/firmware/a225_pm4.fw:system/etc/firmware/a225_pm4.fw	\
	device/sony/tamsui-common/prebuilt/etc/firmware/leia_pfp_470.fw:system/etc/firmware/leia_pfp_470.fw	\
	device/sony/tamsui-common/prebuilt/etc/firmware/leia_pm4_470.fw:system/etc/firmware/leia_pm4_470.fw	\
	device/sony/tamsui-common/prebuilt/etc/firmware/yamato_pfp.fw:system/etc/firmware/yamato_pfp.fw	\
	device/sony/tamsui-common/prebuilt/etc/firmware/yamato_pm4.fw:system/etc/firmware/yamato_pm4.fw	\
	device/sony/tamsui-common/prebuilt/lib/libc2d2_z180.so:system/lib/libc2d2_z180.so	\
	device/sony/tamsui-common/prebuilt/lib/libC2D2.so:system/lib/libC2D2.so	\
	device/sony/tamsui-common/prebuilt/lib/libgsl.so:system/lib/libgsl.so	\
	device/sony/tamsui-common/prebuilt/lib/libOpenVG.so:system/lib/libOpenVG.so	\
	device/sony/tamsui-common/prebuilt/lib/libsc-a2xx.so:system/lib/libsc-a2xx.so	\
	device/sony/tamsui-common/prebuilt/lib/egl/eglsubAndroid.so:system/lib/egl/eglsubAndroid.so	\
	device/sony/tamsui-common/prebuilt/lib/egl/libEGL_adreno200.so:system/lib/egl/libEGL_adreno200.so	\
	device/sony/tamsui-common/prebuilt/lib/egl/libGLESv1_CM_adreno200.so:system/lib/egl/libGLESv1_CM_adreno200.so	\
	device/sony/tamsui-common/prebuilt/lib/egl/libGLESv2_adreno200.so:system/lib/egl/libGLESv2_adreno200.so	\
	device/sony/tamsui-common/prebuilt/lib/egl/libGLESv2S3D_adreno200.so:system/lib/egl/libGLESv2S3D_adreno200.so	\
	device/sony/tamsui-common/prebuilt/lib/egl/libq3dtools_adreno200.so:system/lib/egl/libq3dtools_adreno200.so	


# Common Qualcomm scripts
PRODUCT_COPY_FILES += \
    device/sony/tamsui-common/config/init.qcom.efs.sync.sh:system/etc/init.qcom.efs.sync.sh \
    device/sony/tamsui-common/config/mtp_boot_fix.sh:system/bin/mtp_boot_fix.sh

# thermald config
PRODUCT_COPY_FILES += \
    device/sony/tamsui-common/config/thermald.conf:system/etc/thermald.conf

# QCOM Display
PRODUCT_PACKAGES += \
    copybit.msm7x27a \
    gralloc.msm7x27a \
    hwcomposer.msm7x27a \
    libgenlock \
    libmemalloc \
    liboverlay \
    libqdutils \
    libtilerenderer \
    memtrack.msm7x27a

# Audio
PRODUCT_PACKAGES += \
    audio.a2dp.default \
    audio.primary.msm7x27a \
    audio.r_submix.default \
    audio_policy.conf \
    libaudioutils

PRODUCT_COPY_FILES += \
    device/sony/tamsui-common/config/media_profiles.xml:system/etc/media_profiles.xml \
    device/sony/tamsui-common/config/media_codecs.xml:system/etc/media_codecs.xml \
    frameworks/av/media/libstagefright/data/media_codecs_google_audio.xml:system/etc/media_codecs_google_audio.xml \
    frameworks/av/media/libstagefright/data/media_codecs_google_telephony.xml:system/etc/media_codecs_google_telephony.xml \
    frameworks/av/media/libstagefright/data/media_codecs_google_video.xml:system/etc/media_codecs_google_video.xml \
    device/sony/tamsui-common/config/AudioFilter.csv:system/etc/AudioFilter.csv

# QCOM Power
PRODUCT_PACKAGES += \
    power.msm7x27a \

# Omx
PRODUCT_PACKAGES += \
    libOmxCore \
    libstagefrighthw

# Bluetooth (disabled for Milestone 1)

PRODUCT_COPY_FILES += \
	device/sony/tamsui-common/config/bt_vendor.conf:system/etc/bluetooth/bt_vendor.conf

# GPS
PRODUCT_PACKAGES += \
    gps.msm7x27a \
    libloc_api-rpc-qc \
    libloc_eng \
    libloc_core \
    libgps.utils \
    librpc \
    libcommondefs

# Light
# Camera
PRODUCT_PACKAGES += \
    camera.msm7x27a

PRODUCT_PACKAGES += \
    lights.msm7x27a \
    vibrator.msm7x27a \
    sensors.msm7x27a

# Misc
PRODUCT_PACKAGES += \
    com.android.future.usb.accessory

# FmRadio
#PRODUCT_PACKAGES += \
#    FmRadioReceiver

# Static busybox for combinedroot boot.img
PRODUCT_PACKAGES += \
    static_busybox

# Filesystem management tools
PRODUCT_PACKAGES += \
    make_ext4fs \
    setup_fs

# We have enough storage space to hold precise GC data
PRODUCT_TAGS += dalvik.gc.type-precise

PRODUCT_BUILD_PROP_OVERRIDES += BUILD_UTC_DATE=0

# system props for the MM modules
PRODUCT_PROPERTY_OVERRIDES += \
   media.stagefright.enable-player=true \
   media.stagefright.enable-meta=false \
   media.stagefright.enable-scan=true \
   media.stagefright.enable-http=true \
   media.stagefright.enable-fma2dp=true \
   media.stagefright.enable-aac=true \
   media.stagefright.enable-qcp=true \
   debug.camcorder.disablemeta=1

# Radio
PRODUCT_PROPERTY_OVERRIDES += \
    ro.telephony.ril_class=RIL \
    ro.telephony.ril.v3=skipnullaid \
    ro.telephony.ril.config=skipnullaid \
    rild.libpath=/system/lib/libril-qc-1.so \
    rild.libargs=-d/dev/smd0 \
    ril.subscription.types=NV,RUIM \
    DEVICE_PROVISIONED=1 \
    keyguard.no_require_sim=1 \
    ro.ril.hsxpa=1 \
    ro.ril.gprsclass=10 \
    ro.use_data_netmgrd=true \
    persist.data_netmgrd_nint=3 \
    ro.ril.transmitpower=true

# Graphics
PRODUCT_PROPERTY_OVERRIDES += \
    ro.opengles.version=131072 \
    com.qc.hardware=true \
    debug.sf.hw=1 \
    debug.composition.type=mdp \
    debug.gralloc.map_fb_memory=1 \
    ro.bq.gpu_to_cpu_unsupported=1

## Reference values from CAF
PRODUCT_PROPERTY_OVERRIDES += \
    debug.hwui.render_dirty_regions=false \
    hwui.render_dirty_regions=false \
    ro.max.fling_velocity=4000

# QCOM CpuGovernorService
PRODUCT_PROPERTY_OVERRIDES += \
    dev.pm.dyn_samplingrate=1

# Wifi
PRODUCT_PROPERTY_OVERRIDES += \
    wifi.interface=wlan0 \
    wifi.supplicant_scan_interval=30

PRODUCT_PROPERTY_OVERRIDES += \
    hw.fm.isAnalog=true

PRODUCT_PROPERTY_OVERRIDES += \
    sys.mem.max_hidden_apps=10 \
    ro.config.low_ram=true \
    persist.sys.force_highendgfx=true \
    dalvik.vm.dex2oat-threads=1 \
    dalvik.vm.dex2oat-Xms=32m \
    dalvik.vm.dex2oat-Xmx=96m \
    dalvik.vm.image-dex2oat-threads=1 \
    dalvik.vm.image-dex2oat-Xmx=128m \
    dalvik.vm.dex2oat-filter=space \
    dalvik.vm.image-dex2oat-filter=space \
    dalvik.vm.dex2oat-flags=--no-watch-dog \
    ro.sys.fw.bg_apps_limit=4 \
    config.disable_atlas=true

# $(call inherit-product, vendor/sony/qcom-common/qcom-common-vendor.mk)

# $(call inherit-product, vendor/sony/tamsui-common/common-vendor.mk)
