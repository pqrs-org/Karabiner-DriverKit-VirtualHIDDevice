all:
	xcodebuild -project constructor-exception-test.xcodeproj -configuration Release -alltargets SYMROOT="$(CURDIR)/build" CODE_SIGNING_ALLOWED=NO
	$(MAKE) run

clean:
	rm -rf build

run:
	./build/Release/test
