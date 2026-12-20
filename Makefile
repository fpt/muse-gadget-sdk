# Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 with the "Hey Muse" wake word,
# Japanese captions and replies spoken by OpenAI (gpt-realtime-2.1-mini), through esp32/tools/muse/board.sh and avatar.py.
#
#   make                build
#   make flash          build and flash
#   make monitor        reset the board and print its log for SECS seconds
#   make fm             flash, then monitor
#   make avatar         ask Muse for your avatar, build it in and flash it
#   make avatar-status  which avatar the next build uses
#
# Overrides, for example:
#   make flash PORT=/dev/cu.xxx    another serial port
#   make flash WAKEWORD= JA= TTS=  without the wake word, Japanese or speech
#   make avatar EDIT="bigger ears" change the avatar you have
#   make monitor SECS=60
# The SDK token comes from ~/.config/muse-gadgets/sdkconfig.sdk_token and the
# OpenAI key from ~/.config/muse-gadgets/sdkconfig.openai_key. An image built
# with them holds them: don't share it or the esp32/build-* directories.

BOARD    ?= p4lcd43
WAKEWORD ?= 1
JA       ?= 1
TTS      ?= 1
SECS     ?= 30
EDIT     ?=
IDF      ?= $(HOME)/esp/esp-idf-v6
PORT     ?= $(firstword $(wildcard /dev/cu.wchusbserial*))

# board.sh and avatar.py take an option when its variable is set and not
# empty, so an empty one is left out rather than passed as "".
OPTS := $(if $(strip $(WAKEWORD)),MUSE_WAKEWORD=1) $(if $(strip $(JA)),MUSE_JA=1) $(if $(strip $(TTS)),MUSE_TTS=1)
ENV  := export PATH=/opt/homebrew/bin:$$PATH && . $(IDF)/export.sh >/dev/null 2>&1 && cd esp32 && \
        env -u MUSE_WAKEWORD -u MUSE_JA -u MUSE_TTS $(OPTS)

.PHONY: build flash monitor fm avatar avatar-status port

build:
	$(ENV) tools/muse/board.sh build $(BOARD)

flash: port
	$(ENV) tools/muse/board.sh flash $(BOARD) $(PORT)

monitor: port
	$(ENV) python3 tools/muse/monitor.py $(PORT) $(SECS)

fm: flash monitor

avatar: port
	$(ENV) python3 tools/muse/avatar.py --port $(PORT) --board $(BOARD) $(if $(strip $(EDIT)),--edit "$(EDIT)")

avatar-status:
	$(ENV) python3 tools/muse/avatar.py --status

port:
	@test -n "$(PORT)" || { echo "No board found: plug it in or pass PORT=/dev/cu.xxx" >&2; exit 1; }
