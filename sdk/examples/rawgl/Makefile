# The paletted tiles for the MiSTer, in the SDK's build container: ../../toolchain/sdk.sh make dist
#   make        the program
#   make dist   dist/: a standalone port, ready to copy to the card's top folder (/media/fat):
#               sdk-rawgl/ (the program, its start script, the SDK's core and libraries, the
#               launcher) and Scripts/sdk_rawgl_setup.sh, which the player runs once
SDK ?= $(abspath ../..)
CC := arm-linux-gnueabihf-gcc
CFLAGS := -O2 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -Wall -Wextra -I$(SDK)/include
LDLIBS := -ldl -lm

NAME := SDK Raw GL
DIR := sdk-rawgl
SETUP := sdk_rawgl_setup.sh

rawgl: rawgl.c
	$(CC) $(CFLAGS) -o $@ $< $(LDLIBS)

dist: rawgl
	rm -rf dist && mkdir -p "dist/$(DIR)/core" "dist/$(DIR)/lib" dist/Scripts
	cp rawgl run.sh "dist/$(DIR)/"
	cp "$(SDK)/core/Pinedra SDK.rbf" "dist/$(DIR)/core/$(NAME).rbf"
	cp $(SDK)/lib/*.so.[0-9]* $(SDK)/lib/segv_report.so "dist/$(DIR)/lib/"     # as programs load them (no link names: symbolic links)
	cp $(SDK)/standalone/launcher.sh "dist/$(DIR)/"
	printf '%s|run.sh\n' "$(NAME)" > "dist/$(DIR)/launcher.txt"
	sed -e 's|^PORT_DIR=.*|PORT_DIR=/media/fat/$(DIR)|' -e 's|^CORE=.*|CORE="$(DIR)/core/$(NAME)"|' \
	    -e 's|^MENU_DIR=.*|MENU_DIR="/media/fat/_Pinedra SDK"|' -e 's|^SHORTCUTS=.*|SHORTCUTS=("$(NAME)\|$(NAME)")|' \
	    $(SDK)/standalone/setup.sh > dist/Scripts/$(SETUP)
	chmod +x "dist/$(DIR)/run.sh" "dist/$(DIR)/launcher.sh" dist/Scripts/$(SETUP)

clean:
	rm -rf rawgl dist
