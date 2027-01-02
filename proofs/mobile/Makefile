OUT ?= $(CURDIR)/generated
OBJECTS ?= $(OUT)/workspace
ARCHIVES ?= $(OUT)/runtime
XCODEGEN ?= xcodegen
LLVM ?= $(ANDROID_NDK_HOME)/toolchains/llvm/prebuilt/linux-x86_64
HIRSEL ?= hirsel

.PHONY: workspace gradle xcode

workspace:
	mkdir -p "$(OBJECTS)"
	cp -R ../../ui_core ../../ui_edit ../../ui_text ../../ui_app ../../ui_widgets ../../spatial_rtree app "$(OBJECTS)/"
	printf '%s\n' 'pkg_v1.Workspace(members: ["ui_text", "ui_edit", "ui_core", "ui_widgets", "ui_app", "spatial_rtree", "app"])' > "$(OBJECTS)/hirsel.hdata"
	cd "$(OBJECTS)" && "$(HIRSEL)" check app --offline

gradle:
	mkdir -p "$(OUT)/android/src/main"
	cp android/*.gradle "$(OUT)/android/"
	cp -R android/src/main/AndroidManifest.xml android/src/main/java "$(OUT)/android/src/main/"
	$(call library,arm64-v8a,aarch64,arm64,-mno-outline-atomics)
	$(call library,x86_64,x86_64,x86_64)

define library
	mkdir -p "$(OUT)/android/src/main/jniLibs/$(1)"
	"$(LLVM)/bin/llvm-ar" rcs "$(OUT)/notes-$(3).a" "$(OBJECTS)/$(2)-unknown-linux-gnu.o"
	"$(LLVM)/bin/$(2)-linux-android35-clang" -shared -fPIC -O2 $(4) \
	    -Wl,-z,defs,-z,max-page-size=16384,--wrap=bzero,--wrap=__errno_location,--exclude-libs,ALL \
	    bridge.c android/surface.c "$(OUT)/notes-$(3).a" "$(ARCHIVES)/trace-linux-$(3).a" \
	    -llog -ljnigraphics -lvulkan -landroid -o "$(OUT)/android/src/main/jniLibs/$(1)/libnotes.so"
endef

xcode:
	mkdir -p "$(OUT)/ios"
	cp bridge.c bridge.h "$(OUT)/"
	cp -R ios/App ios/Tests ios/project.yml "$(OUT)/ios/"
	xcrun libtool -static -o "$(OUT)/ios/libsim.a" "$(OBJECTS)/aarch64-apple-ios-sim.o" "$(ARCHIVES)/trace-ios-sim-arm64.a"
	xcrun libtool -static -o "$(OUT)/ios/libdevice.a" "$(OBJECTS)/aarch64-apple-ios.o" "$(ARCHIVES)/trace-ios-arm64.a"
	cd "$(OUT)/ios" && "$(XCODEGEN)" generate
