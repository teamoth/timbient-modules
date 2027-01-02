#!/bin/bash
# Tries the Android app on the simulated phone: opens it, loads and blends sessions, sends it behind, and keeps pictures of each step
set -u; P=com.timbient.modules; O=android-try; mkdir -p $O; FAIL=0
bad() { echo "WRONG: $1"; FAIL=1; }; shot() { adb exec-out screencap -p > "$O/$1.png"; }; alive() { adb shell pidof $P > /dev/null || { bad "not running $1"; adb logcat -d | grep -i -A40 "fatal\|backtrace\|AndroidRuntime" | tail -80; }; }
adb shell settings put global hide_error_dialogs 1   # (its own home screen can freeze, and the box saying so takes every tap)
adb install -r "$1" || exit 1; adb shell pm grant $P android.permission.POST_NOTIFICATIONS; adb logcat -c
sleep 45   # (the phone settles first: its home screen can come up over whatever's open)
front() { adb shell dumpsys window | grep mCurrentFocus | grep -q "$P" || { echo "(brought back to the front)"; adb shell am start -W -n $P/.TimbientActivity > /dev/null; sleep 4; }; }
adb shell am start -W -n $P/.TimbientActivity; sleep 14; front; alive "after opening"; shot 0-keep; adb shell input keyevent BACK; sleep 1; front; shot 1-open
# two sessions in its list
adb push tests/fixtures/web_test.tmbnt /data/local/tmp/a.tmbnt; adb push tests/fixtures/web_test.tmbnt /data/local/tmp/b.tmbnt; adb push tests/fixtures/phone_many.tmbnt /data/local/tmp/c.tmbnt; adb shell chmod 644 /data/local/tmp/a.tmbnt /data/local/tmp/b.tmbnt /data/local/tmp/c.tmbnt
adb shell run-as $P find . -maxdepth 4 | head -40
D="files/Timbient\ Modules/Sessions"; adb shell "run-as $P sh -c 'mkdir -p $D && cat /data/local/tmp/a.tmbnt > $D/first.tmbnt && cat /data/local/tmp/b.tmbnt > $D/second.tmbnt && cat /data/local/tmp/c.tmbnt > $D/zmany.tmbnt && ls -la $D'"
S=$(adb shell wm size | grep -o '[0-9]*x[0-9]*' | tail -1); W=${S%x*}; H=${S#*x}; echo "screen $W x $H"
# where things are, in the app's own pixels (the menus' scale: the screen's width / 250, then a quarter more)
SC=$(python3 -c "print(max(2, round(min($W,$H)/250))*1.25)"); SB=0; for k in 1 2 3 4 5; do V=$(adb shell dumpsys window | grep -o 'type=statusBars frame=\[0,0\]\[[0-9]*,[0-9]*\]' | grep -o ',[0-9]*\]$' | tr -d ',]' | sort -n | tail -1); [ "${V:-0}" -gt "$SB" ] && SB=$V; [ "$SB" -gt 100 ] && break; sleep 2; done   # (just after it starts, it can give a smaller one)
echo "scale $SC, status bar $SB"
tap() { front; local p; p=$(python3 -c "print(int($1*$SC), int($2*$SC+$SB))"); adb shell input swipe $p $p 70; sleep 2; }   # (a finger down for 70 ms)
tap 12 5; shot 2-add; adb shell input keyevent BACK; sleep 1
tap 45 5; shot 3-sessions-menu
tap 60 $(python3 -c "print(31+2+13*2+6)"); shot 4-open-list
echo "$S $SC $SB" > $O/size.txt
adb shell input keyevent BACK; sleep 1; alive "after the list"
# OPEN the first of them, then BLEND TO the second (the blend carries on behind the home screen, below)
tap 45 5; tap 60 59; tap 29 110; tap 30 274; sleep 2; alive "after opening a session"; shot 4b-opened; adb shell "run-as $P grep -o 'clock' files/autosave.json" | grep -q clock || bad "the session did not open"
adb shell input swipe $((W/2)) $((H/2)) $((W/2)) $((H/2)) 900; sleep 1; shot 4c-long-press; adb shell input keyevent BACK; sleep 1
tap 6 5; tap 20 61; shot 4d-voices; tap 20 $(python3 -c "print(31+2+13*16+6)"); sleep 1; alive "after adding a voice"; shot 4e-added
tap 45 5; tap 60 72; tap 29 123; tap 30 274; sleep 5; alive "while blending"; shot 4f-blending
adb shell input swipe $((W/2)) $((H*3/4)) $((W/3)) $((H/2)) 400; sleep 1; shot 5-moved
adb shell dumpsys audio | grep -i "$P\|usage=USAGE_MEDIA" | head -10 | tee $O/audio.txt; grep -q "state:started" $O/audio.txt || bad "no sound is playing"
adb shell input keyevent HOME; sleep 32; alive "behind the home screen"; shot 6-home; adb shell dumpsys audio | grep -i "usage=USAGE_MEDIA" | grep -q "state:started" || bad "the sound stopped behind the home screen"
adb shell dumpsys activity services $P | grep -i "isForeground" | head -3
adb shell am start -n $P/.TimbientActivity; sleep 5; alive "after coming back"; shot 7-back
# taking turns: a call comes in (silence, then back), PAUSE and PLAY from the notification, and the share menu
focus() { adb shell dumpsys audio | grep -A4 "Audio Focus stack" | grep -q "$P"; }; focus || bad "it did not ask for the sound"
adb emu gsm call 5551234; sleep 6; adb shell dumpsys audio | grep -A8 "Audio Focus stack" | head -9 > $O/focus.txt; adb emu gsm cancel 5551234; sleep 5; front; shot 8-after-call; focus || bad "it did not get the sound back after a call"
adb root > /dev/null 2>&1; sleep 4; adb wait-for-device; adb shell am start-service -n $P/.PlayService -a toggle; sleep 3; front; shot 9-paused; focus && bad "paused, but still holding the sound"
tap 60 37; sleep 1; shot 9b-carry-on; focus || bad "a tap did not carry on"
tap 45 5; tap 40 $(python3 -c "print(31+2+13*8+6)"); sleep 3; shot 9c-share; alive "after SHARE"; adb shell ls /data/data/$P/files/share | grep -q "^second.tmbnt" || bad "the shared file has the wrong name"; adb shell input keyevent BACK; sleep 1
adb shell am start -a android.intent.action.SEND -t application/octet-stream --eu android.intent.extra.STREAM content://com.timbient.modules.share/second.tmbnt -n $P/.TimbientActivity; sleep 5; shot 9d-shared-in; adb shell "ls -la /data/data/$P/files/Timbient*/Sessions" | tee -a $O/focus.txt; grep -q "second 2.tmbnt" $O/focus.txt || bad "a session shared to it did not come in"; adb shell ls -la /data/data/$P/files/share | tee -a $O/focus.txt; adb shell input keyevent BACK; sleep 1
adb shell input keyevent BACK; sleep 1; tap 45 5; tap 60 59; tap 29 149; tap 30 274; sleep 6; shot 9e-many; sleep 20; shot 9f-many-later; alive "with many modules"   # (one with a good many kinds of module: the fourth in the list)
adb logcat -d | grep "THE SOUND:" && bad "the sound stopped"
adb logcat -d | grep -i "timbient\|SDL/\|libmain\|AAudio\|FATAL" | tail -150 > $O/log.txt
exit $FAIL
