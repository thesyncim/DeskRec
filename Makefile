APP_NAME   := DeskRec
BUILD_DIR  := build
APP_BUNDLE := $(BUILD_DIR)/$(APP_NAME).app
MACOS_DIR  := $(APP_BUNDLE)/Contents/MacOS
RES_DIR    := $(APP_BUNDLE)/Contents/Resources

CC         := clang
SWIFTC     := swiftc
MIN_MACOS  := 14.2

C_SRC      := Sources/MP3Encoder/mp3enc.c
C_HDR      := Sources/MP3Encoder/mp3enc.h
SWIFT_SRCS := Sources/DeskRec/AudioTapRecorder.swift \
              Sources/DeskRec/RecorderViewModel.swift \
              Sources/DeskRec/MenuBarUI.swift \
              Sources/DeskRec/main.swift

FRAMEWORKS := -framework AppKit -framework SwiftUI -framework CoreAudio -framework AudioToolbox -framework Combine

.PHONY: all app universal dmg test zip clean

all: app

app: $(APP_BUNDLE)

$(BUILD_DIR)/mp3enc.o: $(C_SRC) $(C_HDR) Sources/MP3Encoder/mp3_huff_tables.h
	@mkdir -p $(BUILD_DIR)
	$(CC) -O2 -Wall -Wextra -mmacosx-version-min=$(MIN_MACOS) -c $(C_SRC) -o $@

$(APP_BUNDLE): $(BUILD_DIR)/mp3enc.o $(SWIFT_SRCS) Resources/Info.plist
	@mkdir -p $(MACOS_DIR) $(RES_DIR)
	$(SWIFTC) -O \
		-target arm64-apple-macosx$(MIN_MACOS) \
		-import-objc-header $(C_HDR) \
		$(SWIFT_SRCS) \
		$(BUILD_DIR)/mp3enc.o \
		$(FRAMEWORKS) \
		-lm \
		-o $(MACOS_DIR)/$(APP_NAME)
	cp Resources/Info.plist $(APP_BUNDLE)/Contents/Info.plist
	codesign --force --deep --sign - $(APP_BUNDLE)
	@echo "Built $(APP_BUNDLE) successfully."

universal: Resources/Info.plist $(C_SRC) $(C_HDR) $(SWIFT_SRCS)
	@mkdir -p $(MACOS_DIR) $(RES_DIR) $(BUILD_DIR)/arm64 $(BUILD_DIR)/x86_64
	$(CC) -O2 -arch arm64 -mmacosx-version-min=$(MIN_MACOS) -c $(C_SRC) -o $(BUILD_DIR)/arm64/mp3enc.o
	$(CC) -O2 -arch x86_64 -mmacosx-version-min=$(MIN_MACOS) -c $(C_SRC) -o $(BUILD_DIR)/x86_64/mp3enc.o
	$(SWIFTC) -O -target arm64-apple-macosx$(MIN_MACOS) -import-objc-header $(C_HDR) $(SWIFT_SRCS) $(BUILD_DIR)/arm64/mp3enc.o $(FRAMEWORKS) -lm -o $(BUILD_DIR)/arm64/$(APP_NAME)
	$(SWIFTC) -O -target x86_64-apple-macosx$(MIN_MACOS) -import-objc-header $(C_HDR) $(SWIFT_SRCS) $(BUILD_DIR)/x86_64/mp3enc.o $(FRAMEWORKS) -lm -o $(BUILD_DIR)/x86_64/$(APP_NAME)
	lipo -create -output $(MACOS_DIR)/$(APP_NAME) $(BUILD_DIR)/arm64/$(APP_NAME) $(BUILD_DIR)/x86_64/$(APP_NAME)
	cp Resources/Info.plist $(APP_BUNDLE)/Contents/Info.plist
	codesign --force --deep --sign - $(APP_BUNDLE)
	@echo "Built universal $(APP_BUNDLE) (arm64 + x86_64)."

dmg: universal
	@rm -rf $(BUILD_DIR)/dmg-stage $(BUILD_DIR)/$(APP_NAME).dmg
	@mkdir -p $(BUILD_DIR)/dmg-stage
	cp -R $(APP_BUNDLE) $(BUILD_DIR)/dmg-stage/
	ln -s /Applications $(BUILD_DIR)/dmg-stage/Applications
	hdiutil create -volname "$(APP_NAME)" -srcfolder $(BUILD_DIR)/dmg-stage -ov -format UDZO $(BUILD_DIR)/$(APP_NAME).dmg
	@rm -rf $(BUILD_DIR)/dmg-stage
	@echo "Created $(BUILD_DIR)/$(APP_NAME).dmg"

zip: universal
	@rm -f $(BUILD_DIR)/$(APP_NAME).zip
	ditto -c -k --sequesterRsrc --keepParent $(APP_BUNDLE) $(BUILD_DIR)/$(APP_NAME).zip
	@echo "Created $(BUILD_DIR)/$(APP_NAME).zip"

test:
	@mkdir -p $(BUILD_DIR)
	$(CC) -O2 -Wall -Wextra -ISources/MP3Encoder $(C_SRC) Tests/test_mp3enc.c -framework AudioToolbox -framework CoreFoundation -lm -o $(BUILD_DIR)/test_mp3enc
	$(BUILD_DIR)/test_mp3enc

clean:
	rm -rf $(BUILD_DIR)
