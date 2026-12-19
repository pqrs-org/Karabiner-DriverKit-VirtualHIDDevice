all:
	/usr/bin/python3 ../../scripts/update_version.py
	xcodebuild -configuration Release -alltargets SYMROOT="$(CURDIR)/build"

clean:
	rm -rf build

xcode:
	open Karabiner-VirtualHIDDevice-Manager.xcodeproj

codesign:
	$(MAKE) -C .. codesign
