#!/bin/zsh
# Download the Android NDK and the OpenXR loader once, and link them into every game folder.
set -e
cd "$(dirname "$0")"
ndk_ver=r27d
xr_ver=1.1.65
mkdir -p sdk/ndk sdk/openxr/x
if [[ ! -d sdk/ndk/android-ndk-$ndk_ver ]]; then
    curl -fL -o sdk/ndk/ndk.zip https://dl.google.com/android/repository/android-ndk-$ndk_ver-darwin.zip
    unzip -q sdk/ndk/ndk.zip -d sdk/ndk
    rm sdk/ndk/ndk.zip
fi
if [[ ! -d sdk/openxr/x/jni ]]; then
    curl -fL -o sdk/openxr/loader.aar https://repo1.maven.org/maven2/org/khronos/openxr/openxr_loader_for_android/$xr_ver/openxr_loader_for_android-$xr_ver.aar
    unzip -qo sdk/openxr/loader.aar -d sdk/openxr/x
fi
for game in */quest(:h); do
    mkdir -p $game/build
    [[ -e $game/build/sdk ]] || ln -s ../../sdk $game/build/sdk
done
echo "Android NDK and OpenXR loader are ready."
