#!/system/bin/sh
# PGO training of malisx2 for Android (as the Linux profile is taken, malisx2 docs/building.md):
# azahar-nano in normal Android (AzaharSf) on the instrumented package gpu_drivers/malisx2-gen,
# each game with its pipeline caches put aside so everything compiles anew (put back after; the
# training run's own cache is deleted). Castlevania is not trained on (it is what is measured).
#   az-mx2train.sh <pipeline cache dir> "<tid>:<rom>:<seconds>:<slot or ->:<seconds after the slot>"
# (":" between the fields: mksh takes "|" in a ${v%%pattern} for an alternative) ...
# The driver writes /data/local/tmp/mx2pgo/mx2-<pid>.profraw every 5 s.
SH=$1; shift
OUT=/data/local/tmp/b1/mx2train
HOLD=/data/local/tmp/b1/mx2hold
P=sys.gammaos.azahar_nano
mkdir -p $OUT $HOLD /data/local/tmp/mx2pgo
chmod 777 /data/local/tmp/mx2pgo
rm -f /data/local/tmp/mx2pgo/*
waitprop() { i=0; while [ "$(getprop $1)" != "$2" ] && [ $i -lt $3 ]; do sleep 1; i=$((i+1)); done; [ "$(getprop $1)" = "$2" ]; }
mark() { log -t aznce "$*"; echo "$(date +%T) $*" >> $OUT/steps.txt; }
DRV0=$(getprop persist.gammaos.azahar_nano.gpu_driver)
FF0=$(getprop persist.gammaos.azahar_nano.ff_speed)
NCE0=$(getprop persist.gammaos.azahar_nano.nce)
echo "gpu_driver='$DRV0' ff_speed='$FF0' nce='$NCE0'" > $OUT/saved.txt
setprop persist.gammaos.azahar_nano.ff_speed 0
setprop persist.gammaos.azahar_nano.nce 0
setprop persist.gammaos.azahar_nano.gpu_driver malisx2-gen
logcat -c
logcat -v time > $OUT/log.txt &
LC=$!
for g in "$@"; do
    tid=${g%%:*}; r=${g#*:}; rom=${r%%:*}; r=${r#*:}; secs=${r%%:*}; r=${r#*:}; slot=${r%%:*}; after=${r#*:}
    case $tid in 000400000*) ;; *) mark "bad title id '$tid'"; continue;; esac
    for f in $SH/$tid*; do [ -f "$f" ] && mv "$f" $HOLD/; done
    mark "train $tid start, caches put aside: $(ls $HOLD | grep -c $tid)"
    input keyevent KEYCODE_WAKEUP
    am start -n com.gammaos.azaharsf/.AzaharSfActivity -a android.intent.action.MAIN -e ROM "$rom" >/dev/null
    if ! waitprop $P.session 1 60; then mark "train $tid session did not start"; else
        sleep $secs
        if [ "$slot" != - ]; then
            setprop $P.load_state $slot
            sleep 8
            setprop $P.ff 1
            sleep $after
            setprop $P.ff 0
        fi
        sleep 7   # (the driver's last profile write)
        mark "train $tid quit, profiles $(ls /data/local/tmp/mx2pgo | wc -l)"
        setprop $P.quit 1
        waitprop $P.session 0 60 || mark "train $tid session did not end"
        sleep 6
    fi
    for f in $SH/$tid*; do [ -f "$f" ] && rm -f "$f"; done
    for f in $HOLD/$tid*; do [ -f "$f" ] && mv "$f" $SH/; done
    mark "train $tid done, caches back: $(ls $SH | grep -c $tid)"
done
setprop persist.gammaos.azahar_nano.gpu_driver "$DRV0"
setprop persist.gammaos.azahar_nano.ff_speed "$FF0"
setprop persist.gammaos.azahar_nano.nce "$NCE0"
mark "done, gpu_driver='$(getprop persist.gammaos.azahar_nano.gpu_driver)', profiles: $(ls -la /data/local/tmp/mx2pgo | tail -n +2 | wc -l)"
sleep 2
kill $LC
