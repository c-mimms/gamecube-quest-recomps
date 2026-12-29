#!/bin/zsh
# Build build/luigis-mansion-quest.apk. Run ./build.sh first to translate main.dol.
set -e
cd "$(dirname "$0")/.."
sdk=${ANDROID_HOME:-$HOME/Library/Android/sdk}; tools=$sdk/build-tools/35.0.0
ndk=build/sdk/ndk/android-ndk-r27d; xr=build/sdk/openxr/x; glue=$ndk/sources/android/native_app_glue
export JAVA_HOME=${JAVA_HOME:-/opt/homebrew/opt/openjdk@17}
export cc=$ndk/toolchains/llvm/prebuilt/darwin-x86_64/bin/aarch64-linux-android32-clang
export flags="-O2 -D_GNU_SOURCE -fPIC -fvisibility=hidden -fno-strict-aliasing -ffp-contract=off -Iruntime -Ibuild/gen"
export obj=build/obj-quest
mkdir -p $obj
[[ -f build/gen/decor_assets.h ]] || python3 tools/extract_decor.py
print -l build/gen/*.c | xargs -P 14 -n 1 sh -c 'o=$obj/$(basename "$1" .c).o; if ! cmp -s "$1" "$o.src"; then $cc $flags -w -c "$1" -o "$o" && cp "$1" "$o.src"; fi' _
apk=build/luigis-mansion-quest.apk; loader=$xr/jni/arm64-v8a/libopenxr_loader.so
out=build/quest; rm -rf $out; mkdir -p $out/lib/arm64-v8a
$cc ${=flags} -g -Wall -shared -I$xr/prefab/modules/headers/include -I$glue runtime/*.c quest/quest.c $glue/android_native_app_glue.c $obj/*.o \
    -o $out/lib/arm64-v8a/libluigismansion.so $loader -landroid -laaudio -llog -lEGL -lGLESv3 -lm -u ANativeActivity_onCreate -Wl,--no-undefined
$ndk/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-strip --strip-debug $out/lib/arm64-v8a/libluigismansion.so
cp $loader $out/lib/arm64-v8a/
$tools/aapt2 link --manifest quest/AndroidManifest.xml -I $sdk/platforms/android-35/android.jar -o $out/base.apk
(cd $out && zip -qr base.apk lib)
$tools/zipalign -f 4 $out/base.apk $out/aligned.apk
key=build/debug.keystore
[[ -f $key ]] || $JAVA_HOME/bin/keytool -genkeypair -keystore $key -storepass android -keypass android -alias debug -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Local debug" 2>/dev/null
$tools/apksigner sign --ks $key --ks-pass pass:android --out $apk $out/aligned.apk
ls -l $apk
