#!/system/bin/sh
# (the arguments of this training, in a file: quoting through adb shell and sh -c lost them)
cd /data/local/tmp/b1
exec sh ./az-mx2train.sh /data/system/azahar-nano/shaders/vulkan/pipeline \
  "0004000000053F00:/sdcard/ROMs/n3ds/Super Mario 3D Land (Europe) (En,Fr,De,Es,It,Nl,Pt,Ru) (Rev 2).3ds:40:7:30" \
  "0004000000076500:/sdcard/ROMs/n3ds/Luigi's Mansion 2 (Europe) (En,Fr,De,Es,It,Nl,Pt,Ru).3ds:90:-:0"
