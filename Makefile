# Call of Duty: Black Ops (Mac, Aspyr, Steam 1.19) on Apple Silicon via Recomp-Framework mac32.
#   make starts   collect function starts (the binary is mostly stripped)
#   make gen      translate orig.bin to C (gen/)
#   make app      build build/BlackOpsSP
FW        = Recomp-Framework
GAME_BIN  = orig.bin
TEXT_LO   = 3330
TEXT_HI   = 58b2f5
HLE       = game/hle.txt
APP_NAME  = BlackOpsSP
GAME_SRC  = game/game32.c game/rt_cxx.c game/rt_carbon.c game/rt_objc.c game/rt_agl.c game/rt_al.c
PYTHON    = .venv/bin/python
export RECOMP_EXTRA_STARTS = $(CURDIR)/game/starts.txt
# Bink-Videos ueber FFmpeg (Homebrew)
FFMPEG ?= 1
include $(FW)/mac32/mac32.mk
FRAMEWORKS += -lffi -framework OpenAL

starts:
	$(PYTHON) -I tools/find_starts.py $(GAME_BIN) $(FW)/mac32/tools game/starts.txt
.PHONY: starts
