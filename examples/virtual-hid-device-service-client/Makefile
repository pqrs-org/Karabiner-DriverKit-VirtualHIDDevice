all:
	/usr/bin/python3 ../../scripts/update_version.py
	xcodebuild -configuration Release -alltargets SYMROOT="$(CURDIR)/build"

clean:
	rm -rf build

run:
	sudo ./build/Release/virtual-hid-device-service-client
