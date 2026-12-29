spel2-recomp — Portable Android APK Builder (No Docker Needed)
================================================================

This builder contains ZERO game files, ZERO lifted game code, and ZERO FMOD
binaries. It builds a ready-to-install 16 KB-compatible Android release APK
entirely on your own PC in about 1-2 minutes.

WHAT YOU NEED
-------------
1. Your legal Steam copy of Spelunky 2 (Spel2.exe)
   - In Steam: Right-click Spelunky 2 -> Manage -> Browse local files
2. FMOD Engine Android SDK (2.02.xx, .tar.gz) for sound and music
   - Free download: https://www.fmod.com/download
   - Pick "FMOD Engine" -> a "2.02.xx" version -> "Android" (.tar.gz)
   - (Optional: you can skip it for a silent build)
3. An Android phone: Android 10+ (API 29+), 64-bit arm64-v8a, Vulkan 1.1+

HOW TO BUILD
------------
Windows:
  1. Unzip this folder somewhere simple (for example Desktop\spel2-builder).
  2. Double-click  build-apk.bat
  3. Pick your Spel2.exe, pick your FMOD .tar.gz (or Cancel for silent),
     and choose whether to bundle Spel2.exe inside the APK.
  4. Wait ~1-2 minutes. Your APK will be saved as  spel2-android.apk

Linux:
  1. Extract this archive somewhere simple.
  2. Run:
       ./build-apk.sh --game-dir "/path/to/Spelunky 2" --fmod-sdk "/path/to/fmodstudioapi20236android.tar.gz" --out spel2-android.apk
     (Or run ./build-apk.sh with no arguments for interactive prompts.)

HOW TO INSTALL ON ANDROID
-------------------------
1. Copy  spel2-android.apk  to your phone over USB.
   (If you did NOT bundle Spel2.exe inside the APK, copy Spel2.exe too.)
2. Open your phone's Files app and tap  spel2-android.apk  to install.
   (Allow "Install unknown apps" if Android asks.)
3. Open "Spelunky 2 (Recomp)" and tap "Import Spel2.exe" if prompted.

Note: Keep  spel2-local.keystore  if you want future rebuilt APKs to update
in place without losing your save. Never redistribute built APKs containing
game data or FMOD libraries.

Official repo: https://github.com/S4rtox/spel2-recomp
