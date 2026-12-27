#!/bin/bash

filename=$1
clearname="${filename%.*}"

if [ ! -d build ]; then
	mkdir build;
fi

if [ -z $DISPLAY ]; then
	echo "Display environment variable was unset. Setting to ':0'";
 	export DISPLAY=:0;
fi       

if [ $XDG_SESSION_TYPE != "x11" ]; then
	echo "If you are on wayland - install X11 compatibility layer with" #  `command -v Xwayland ` "
	# TODO: check for X11/Xwayland packages
	#
	# if command -v dpkg-query >/dev/null 2>&1; then
	#    dpkg -l | grep -q xwayland && echo "✅ XWayland (Debian/Ubuntu)"
	#elif command -v rpm >/dev/null 2>&1; then
	#    rpm -qa | grep -qi xwayland Xorg && echo "✅ XWayland (RHEL/Fedora)"
	#elif command -v pacman >/dev/null 2>&1; then
	#    pacman -Q xorg-xwayland >/dev/null 2>&1 && echo "✅ XWayland (Arch)"
	fi

# The engine is main.cpp plus the modules it now shares with the headless
# tests: the object library, placed object geometry and the texture loader.
# Each is compiled separately so a header mistake in one cannot be masked by
# the translation unit that happens to include it.
g++ -Wall -O3 -g -Isrc \
	src/main.cpp \
	src/objects.c \
	src/panel.c \
	src/place_build.c \
	src/texture.c \
	-lX11 -lvulkan -lm -lasound -o build/engine

if [ $? == 0 ]; then
	./build/engine
fi
