PYTHON ?= python3
COMPOSE ?= docker compose
PLUGIN_DIR = /usr/lib/enigma2/python/Plugins/Extensions/MoonlightClient
IPK_FILES = $(wildcard *.py skins/*.xml locale/*/LC_MESSAGES/*.mo) plugin.png
HELPER = bin/moonlight-armhf

.PHONY: dev test dist
dev: bin/moonlight-amd64

bin/moonlight-amd64: tests/testcard.h

bin/moonlight-%: $(wildcard native/*.c native/*.h) native/build.sh native/Dockerfile
	mkdir -p bin
	docker build --build-arg TARGET=$* -t e2-ml-builder:$* - < native/Dockerfile
	docker run --rm --user "$$(id -u):$$(id -g)" -v "$(CURDIR):/plugin" e2-ml-builder:$* sh /plugin/native/build.sh $*

test: dev
	$(PYTHON) -B -m unittest discover -s tests -v
	docker run --rm -v "$(CURDIR):/plugin:ro" e2-ml-builder:amd64 sh -ec '\
		cc -Ithird_party/moonlight-common-c/src /plugin/tests/test-playback.c \
		$$(pkg-config --cflags --libs gstreamer-app-1.0 opus) -lm -o /tmp/test-playback; \
		/tmp/test-playback; \
		cc -Ithird_party/moonlight-common-c/src /plugin/tests/test-gamepad.c \
		$$(pkg-config --cflags --libs glib-2.0 libusb-1.0) -o /tmp/test-pad && /tmp/test-pad'
	sh tests/testcard.sh - | $(COMPOSE) --project-directory .. run --rm --no-deps -T enigma2 bash $(PLUGIN_DIR)/tests/test-enigma2

dist: $(HELPER)
	$(PYTHON) ../tools/build-ipk.py package.control MoonlightClient ../dist $(IPK_FILES) $(HELPER) --executable-files $(HELPER)
