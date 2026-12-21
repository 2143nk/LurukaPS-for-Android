# Android port

This directory contains the Android-specific parts of the project. The Node
server in the repository root is shared with the desktop build; the changes
that make it work with the Android client are ordinary server patches in
`src/`, not part of this directory.

## Components

### `hook/` — LSPosed module (`com.lurukaps`)

Game-side module for the original `com.manjuu.promilia` package. It does not
modify/repackage the game APK. Features:

- Java-side `UnityAdapter` null-Context fix (required for startup).
- Native URL routing to the local server (`http://127.0.0.1:20001`), local SDK
  adapter, login-path fixes, camera anti-blur, and dorm outfit hiding.
- SettingsActivity with the anti-blur / dorm-hide switches.

The module loads `liblurukahook.so` from the game's `nativeLibraryDir`
(`/data/app/.../com.manjuu.promilia-.../lib/arm64/liblurukahook.so`). After
building, copy `out/lib/arm64-v8a/liblurukahook.so` there with root access and
restart the game. The game's `lib/` directory is replaced on game updates, so
the library must be deployed again after an update. The build script runs
`patchelf --replace-needed libz.so.1 libz.so` automatically.

Enable the module in LSPosed and set its scope to `com.manjuu.promilia`.

### `server-app/` — standalone server control app (`com.lurukaps.server`)

Small Android app that owns the Node runtime in its private data directory and
starts/stops it through root (KernelSU/Magisk), imports a form zip, and opens
the GM panel. The runtime itself is **not** committed. Before building, put a
`server_bundle.zip` at `assets/server_bundle.zip` with this layout:

```
node
libs/
server/
  src/main.js
  node_modules/
  ...
```

The app unpacks it into its `filesDir` and runs `node src/main.js` with
`LURUKAPS_HOST=127.0.0.1`, ports `20001` (HTTP), `20002` (game), `20003` (GM).
The server form export (`Tables/`, `Config/`, `tables_index.json`) is imported
from the app's "导入最新表单 (zip)" button. The app needs root permission to
manage the server process.
The generated run script also sets `LURUKAPS_WALL_CLOCK=1` so the Android
client's local paused timer and the server's epoch deadlines stay in sync.

## Building

Generic GNU/Linux or Termux (arm64) with:

- JDK (`javac`, `java`, `keytool`)
- Android SDK platform jar (`android.jar`, API 26+; use `ANDROID_JAR` or
  `ANDROID_HOME`)
- Android SDK build-tools (`aapt`, `d8.jar`, `zipalign`, `apksigner`)
- `clang`/`clang++`, `zip`, `patchelf` for the hook's native library

Useful environment variables: `ANDROID_JAR` / `ANDROID_HOME`, `D8_JAR`,
`AAPT`, `ZIPALIGN`, `APKSIGNER_JAR`, `OUT_APK`, and for signing
`KEYSTORE`, `KEY_ALIAS`, `KS_PASS`, `KEY_PASS`. If no keystore is supplied, a
local debug keystore is generated under `build/` and is git-ignored.

Hook:

```bash
cd android/hook
./build.sh
# output: build/lurukaps.apk and out/lib/arm64-v8a/liblurukahook.so
```

Server control app:

```bash
cd android/server-app
# assets/server_bundle.zip must exist first
./build.sh
# output: build/app.apk
```

## Notes

- Do not commit built APKs, `server_bundle.zip`, `android.jar`, keystores,
  game table exports, or any player save/database.
- ShadowHook is vendored under `hook/third_party/shadowhook/` (MIT); the Xposed
  API 82 stub is in `hook/libs/api-82.jar`.
- The legacy embedded-runtime assets used by early hook builds are no longer
  packaged: the standalone server app owns starting Node.
