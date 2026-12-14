#!/system/bin/sh
[ "$(getprop ro.product.device)" = chopin ] || abort "chopin only"
[ "$(getprop ro.build.version.sdk)" = 37 ] || abort "Android 17 only"
set_perm "$MODPATH/handset" 0 0 0700
set_perm "$MODPATH/service.sh" 0 0 0700
set_perm "$MODPATH/action.sh" 0 0 0700
set_perm "$MODPATH/panel.sh" 0 0 0700
"$MODPATH/handset" inspect || abort "Verify the installed pair before enabling"
ui_print "B 槽点击操作将重启并尝试 A 槽一次。A 槽点击操作只检查状态。"
