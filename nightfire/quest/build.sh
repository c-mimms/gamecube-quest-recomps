#!/bin/zsh
# Build build/nightfire-quest.apk. Run ./build.sh first: it translates the game's code.
# "quest/build.sh fake" makes build/nightfire-fake.apk, which runs in an emulator with a pretend headset.
# "quest/build.sh test" instead makes build/core-test, the game without headset or graphics, to run in an Android shell.
set -e
cd "$(dirname "$0")/.."
sdk=${ANDROID_HOME:-$HOME/Library/Android/sdk}; tools=$sdk/build-tools/35.0.0
ndk=build/sdk/ndk/android-ndk-r27d; xr=build/sdk/openxr/x; glue=$ndk/sources/android/native_app_glue
export JAVA_HOME=${JAVA_HOME:-/opt/homebrew/opt/openjdk@17}
export cc=$ndk/toolchains/llvm/prebuilt/darwin-x86_64/bin/aarch64-linux-android32-clang
export flags="-O2 -D_GNU_SOURCE -fPIC -fvisibility=hidden -fno-strict-aliasing -ffp-contract=off -Iruntime -Ibuild/gen -Ibuild/gen-drv"
export obj=build/obj-quest
export obj_drv=build/obj-quest-drv
mkdir -p $obj $obj_drv
print -l build/gen/*.c | xargs -P 14 -n 1 sh -c 'o=$obj/$(basename "$1" .c).o; if ! cmp -s "$1" "$o.src"; then $cc $flags -w -c "$1" -o "$o" && cp "$1" "$o.src"; fi' _
print -l build/gen-drv/*.c | xargs -P 14 -n 1 sh -c 'o=$obj_drv/$(basename "$1" .c).o; if ! cmp -s "$1" "$o.src"; then $cc $flags -w -c "$1" -o "$o" && cp "$1" "$o.src"; fi' _
if [[ $1 == test ]]; then
    $cc ${=flags} -g -Wall ${$(ls runtime/*.c):#*gpu.c} quest/test/core.c $obj/*.o $obj_drv/*.o -o build/core-test -lm
    exit
fi
apk=build/nightfire-quest.apk; loader=$xr/jni/arm64-v8a/libopenxr_loader.so
if [[ $1 == fake ]]; then
    apk=build/nightfire-fake.apk; loader=build/fake/libopenxr_loader.so; mkdir -p build/fake
    $cc ${=flags} -fvisibility=default -shared -I$xr/prefab/modules/headers/include quest/test/fakexr.c -o $loader -Wl,-soname,libopenxr_loader.so -lGLESv3 -lm
fi
out=build/quest; rm -rf $out; mkdir -p $out/lib/arm64-v8a
$cc ${=flags} -g -Wall -shared -I$xr/prefab/modules/headers/include -I$glue runtime/*.c quest/quest.c $glue/android_native_app_glue.c $obj/*.o $obj_drv/*.o \
    -o $out/lib/arm64-v8a/libnightfire.so $loader -landroid -laaudio -llog -lEGL -lGLESv3 -lm -u ANativeActivity_onCreate -Wl,--no-undefined
$ndk/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-strip --strip-debug $out/lib/arm64-v8a/libnightfire.so
cp $loader $out/lib/arm64-v8a/
$tools/aapt2 link --manifest quest/AndroidManifest.xml -I $sdk/platforms/android-35/android.jar -o $out/base.apk
(cd $out && zip -qr base.apk lib)
$tools/zipalign -f 4 $out/base.apk $out/aligned.apk
key=build/debug.keystore
[[ -f $key ]] || $JAVA_HOME/bin/keytool -genkeypair -keystore $key -storepass android -keypass android -alias debug -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Local debug" 2>/dev/null
$tools/apksigner sign --ks $key --ks-pass pass:android --out $apk $out/aligned.apk
ls -l $apk
