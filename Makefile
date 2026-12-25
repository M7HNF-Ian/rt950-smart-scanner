PKG          := smartscan
COMPS        := main
main_KIND    := app
main_SRCS    := main.c ../../sdk/libs/cecscan.c ../../sdk/libs/dockc.c
EXTRA_CFLAGS := -I../../sdk/libs
ASSETS       := assets.json
include ../../sdk/dock.mk
