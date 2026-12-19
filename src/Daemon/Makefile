all:
	/usr/bin/python3 ../../scripts/update_version.py
	xcodebuild -configuration Release -alltargets SYMROOT="$(CURDIR)/build" $(XCODEBUILD_FLAGS)

clean:
	rm -rf build

xcode:
	open Karabiner-VirtualHIDDevice-Daemon.xcodeproj

codesign:
	$(MAKE) -C .. codesign

run-client:
	sudo ./build/Release/Karabiner-VirtualHIDDevice-Daemon.app/Contents/MacOS/Karabiner-VirtualHIDDevice-Daemon
