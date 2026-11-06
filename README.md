# CharmingReel Menu

Independently versioned DVD, HDMV and BD-J navigation libraries and Android native host bridge. The Android application owns playback, authorized byte transport, session lifecycle and presentation. Menu transport version is **4**; keep the existing JNI descriptor and stream framing compatible, or coordinate an explicit App upgrade.

This repository builds only libudfread, FreeType, libdvdread/libdvdnav, libbluray with BD-J JARs, and the native host. It does not build mpv, FFmpeg or OpenJDK. OpenJDK/Android AWT patches belong in [CharmingReel_Menu_BD_J](https://github.com/CharmingCheung/CharmingReel_Menu_BD_J).

## Build and release

- Push to main: compile and verify menu components for both ARM ABIs on separate Linux runners.
- Pin a published runtime: `python3 scripts/release_dependency.py pin --repository CharmingCheung/CharmingReel_Menu_BD_J --tag v0.1.0 --component bdj-runtime --output dependencies/bdj-runtime.lock.json`. Review and commit the resulting actual source commit and SHA-256 values.
- Configure `NATIVE_RELEASE_TOKEN` with Contents: Read on the runtime repository. The normal GITHUB_TOKEN publishes this repository's releases.
- Push a new `v*` tag: build, fetch the pinned runtime, verify/package the complete APK asset bundle and publish a private prerelease. Manual runs produce artifacts without publishing. Existing versioned assets must never be replaced.

Each `menu-<abi>.tar.gz` contains `bdj/<abi>/manifest.json` and `runtime.zip`, preserving the existing Android asset contract. It includes the pinned JVM so the App downloads a single verified menu asset per ABI; changing menus repackages but does not recompile the JVM. The accompanying JSON binds source commit, toolchain, protocol, runtime dependency and bundle digests. App CI pins that JSON into its dependency lock, verifies downloaded bytes and validates ELF/API24 symbols in the final APK. A missing dependency fails; no source-build fallback.

`build_menu.py --help` and `export_menu.py --help` describe local Linux build/packaging inputs. Sources are checksum-locked; no decryption, server proxy or credentials enter native code. Preserve all source licenses and the per-release build provenance. Private distribution is not a declaration of public licensing readiness or real-device menu acceptance.

Migration origin is recorded in MIGRATION.json. Runtime/menu real-disc limitations from the Android project remain unchanged; compilation, ELF checks and protocol compatibility are separate from playback acceptance.
