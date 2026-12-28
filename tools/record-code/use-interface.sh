# SPDX-License-Identifier: GPL-2.0-or-later
# everything one does with System UI and the home screen; $1 = rounds
size=$(wm size | tail -1 | sed 's/.*: //'); W=${size%x*}; H=${size#*x}; if [ $W -lt $H ]; then t=$W; W=$H; H=$t; fi; echo "$W x $H"
s() { sleep ${1:-0.7}; }; sw() { input swipe $(($1*W/100)) $(($2*H/100)) $(($3*W/100)) $(($4*H/100)) ${5:-250}; s; }; tap() { input tap $(($1*W/100)) $(($2*H/100)); s; }; hold() { sw $1 $2 $1 $2 900; }
r=0; while [ $r -lt ${1:-1} ]; do r=$((r+1))
input keyevent HOME; s; sw 50 80 50 20; sw 50 80 50 30; sw 50 30 50 80; input text cal; s; input keyevent BACK; s; input keyevent BACK; s; input keyevent HOME; s
sw 80 50 20 50; sw 20 50 80 50; hold 50 40; input keyevent BACK; s; hold 20 85; input keyevent BACK; s
cmd notification post -t "Title $r" -S bigtext tag$r "A message $r" >/dev/null; s; cmd notification post -t "Second" -S inbox --line a --line b tag2 "More" >/dev/null; s 1
cmd statusbar expand-notifications; s 1; sw 30 60 30 30; sw 20 40 80 40; cmd statusbar expand-settings; s 1; sw 80 50 20 50; sw 20 50 80 50; tap 60 30; tap 60 30; sw 50 80 50 20; cmd statusbar collapse; s
sw 50 1 50 70 400; sw 50 90 50 10; sw 90 1 90 70 400; input keyevent BACK; s; input keyevent BACK; s
for a in com.android.settings/.Settings com.android.calculator2/.Calculator org.lineageos.etar/com.android.calendar.AllInOneActivity; do am start -n $a >/dev/null; s 1.2; input keyevent BACK; s; input keyevent HOME; s; done
input keyevent APP_SWITCH; s 1; sw 30 50 70 50; sw 70 50 30 50; sw 50 60 50 5; tap 50 50; s 1; input keyevent APP_SWITCH; s; input keyevent APP_SWITCH; s 1; input keyevent HOME; s
input keyevent VOLUME_UP; s 0.3; input keyevent VOLUME_DOWN; s 1.5; input keyevent --longpress POWER; s 1; input keyevent BACK; s; input keyevent SYSRQ; s 2.5
cmd uimode night yes >/dev/null; s 2; cmd uimode night no >/dev/null; s 2
input keyevent SLEEP; s 1.5; input keyevent WAKEUP; s 1.5; sw 50 85 50 20; s; wm dismiss-keyguard; s
settings put system accelerometer_rotation 0; settings put system user_rotation 1; s 1.5; settings put system user_rotation 0; s 1.5
done; input keyevent HOME; dumpsys activity top | grep -E "^ *ACTIVITY" | head -3
