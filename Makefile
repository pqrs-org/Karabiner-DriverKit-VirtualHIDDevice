VERSION = `/usr/bin/python3 scripts/get_version.py package_version`

CLANG_FORMAT_FILES = \
	'*.h' \
	'*.hpp' \
	'*.hpp.in' \
	'*.iig' \
	'*.mm' \
	'*.cpp' \
	':(exclude)docs/vendor/**' \
	':(exclude)vendor/**'

all:
	@echo 'Type `make package`'

package: clean
	bash make-package.sh
	$(MAKE) clean-launch-services-database

build:
	$(MAKE) -C src

clean:
	git clean -x -f -d *

clean-launch-services-database:
	$(MAKE) -C tools/clean-launch-services-database

notarize:
	xcrun notarytool \
		submit dist/Karabiner-DriverKit-VirtualHIDDevice-$(VERSION).pkg \
		--keychain-profile "pqrs.org notarization" \
		--wait
	$(MAKE) staple
	say "notarization completed"

staple:
	xcrun stapler staple dist/Karabiner-DriverKit-VirtualHIDDevice-$(VERSION).pkg

check-staple:
	@xcrun stapler validate `find dist | sort -V | tail -n 1`

.PHONY: format
format: clang-format swift-format xcode-project-format
	clang-format -i -- vendor/pqrs-vendor-lock.json

.PHONY: xcode-project-format
xcode-project-format:
	find src examples tests -name build -prune -o -type f -name '*.xcproj' -print0 | xargs -0 -n 1 sh -c 'xcrun xcprojformatter --update "$$(dirname "$$0")"'

clang-format:
	git ls-files -z -- $(CLANG_FORMAT_FILES) | xargs -0 clang-format -i

swift-format:
	find * -name '*.swift' -print0 | xargs -0 swift-format -i

swiftlint:
	swiftlint

notarized-pkg: package notarize
