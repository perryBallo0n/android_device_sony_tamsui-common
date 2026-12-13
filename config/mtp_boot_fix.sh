#!/system/bin/sh
state=$(getprop sys.usb.state)
case "$state" in
  *mtp*)
    sleep 8
    svc usb setFunction mass_storage
    sleep 3
    pid=$(pidof android.process.media)
    [ -n "$pid" ] && kill -9 "$pid"
    sleep 1
    svc usb setFunction mtp
    sleep 1
    am startservice com.android.providers.media/.MtpService
    ;;
esac