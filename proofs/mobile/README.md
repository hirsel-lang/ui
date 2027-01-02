# Field notes on mobile

One Hirsel program feeds two generated test apps. This directory is a proof branch. The stock CLI cannot supply these objects and archives. The matching experimental driver, runtime changes and exact commands accompany the 2 January 2027 BUILD-MOBILE-RESULT.md in the design notes. Keep the artifacts together. In particular, linking an arbitrary Linux runtime into an Android app will fail.

## Build inputs

Run these commands from this directory. Use an absolute scratch directory for OUT. The workspace target copies the UI packages and app from the same checkout and checks the guest. Build the guest objects in the resulting workspace using the experimental driver. Put the matching runtime archives under OUT/runtime or set ARCHIVES explicitly.

```sh
export OUT="$PWD/generated"
make workspace
```

| Platform | OBJECTS (default OUT/workspace) | ARCHIVES (default OUT/runtime) |
| --- | --- | --- |
| iOS Simulator | aarch64-apple-ios-sim.o | trace-ios-sim-arm64.a |
| iOS device | aarch64-apple-ios.o | trace-ios-arm64.a |
| Android emulator | x86_64-unknown-linux-gnu.o | trace-linux-x86_64.a |
| Android arm64 | aarch64-unknown-linux-gnu.o | trace-linux-arm64.a |

On macOS use XcodeGen 2.44.1 and Xcode 27.3. The app has an iOS 26 minimum for the glass effect. No signing is needed.

```sh
make xcode
cd "$OUT/ios"
xcodebuild -project HirselNotes.xcodeproj -scheme Notes -destination 'generic/platform=iOS' CODE_SIGNING_ALLOWED=NO build
xcodebuild -project HirselNotes.xcodeproj -scheme Notes -destination "id=$SIMULATOR_UDID" -parallel-testing-enabled NO -only-testing:NotesTests/NotesTests/testRowsAndSheet test
```

Run testEdit separately with the Japanese kana software keyboard selected. Run testVoiceOver separately on an iPhone 17 simulator with VoiceOver already active and the introduction dismissed. Verify the focus sequence and the action in the simulator log. The test drives touch exploration using portrait coordinates. A normal button tap alone cannot establish screen reader behavior.

On Linux use JDK 21, Gradle 8.11.1, Android SDK 35 and NDK r29. Set ANDROID_HOME and ANDROID_NDK_HOME. The Gradle project includes both ABIs.

```sh
make gradle
gradle -p "$OUT/android" assembleDebug
adb -s "$EMULATOR" install -r "$OUT/android/build/outputs/apk/debug/HirselNotes-debug.apk"
adb -s "$EMULATOR" shell am start -n ai.hirsel.notes/.Notes
```

The optional checks directory is a separate test APK with a four-key Japanese composition input method restricted to this app and a UiAutomation instrument. Run Rows with an empty draft, the list at the top and the keyboard closed. Test TalkBack separately because UiAutomation takes over accessibility.

## Ownership and limitations

Hirsel handles a rename message and builds 200 keyed titles with ui.turn. The host keeps one edit in flight and replaces pending edits with the latest complete value. A serial worker writes up to 4096 UTF-8 bytes to a temporary draft file, runs the ordinary archive entry, then copies a frame smaller than 16 KiB. Each title has a 32-bit little-endian byte length. Each invocation opens a session. No guest receives a native object or points into the UI thread's state.

The platform keeps a draft across launches. Layout, scrolling, focus and accessibility still belong to the shells. iOS presents a CPU-rasterized strip through Metal and puts the native editor and glass button in the same scene. Android presents a CPU-rasterized bitmap through Vulkan and draws the unfocused editor in that bitmap. Android supplies the focused editor and transparent accessibility views. These minimal renderers assume the tested formats. The Android path synchronizes the queue on every frame. Neither shell implements a persistent guest, full semantic frame exchange or recovery from device loss.
