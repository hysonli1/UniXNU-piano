# scripts/piano/piano.mk — top-level GNU Make driver for UniXNU-piano kernel modules.
#
# Usage (from the device repository root, ALWAYS with a relative -f path):
#   make -f scripts/piano/piano.mk                    # build all registered modules
#   make -f scripts/piano/piano.mk Common             # build Common (deps first)
#   make -f scripts/piano/piano.mk OsProfile
#   make -f scripts/piano/piano.mk list               # modules, archives, deps, SM8750 kit
#   make -f scripts/piano/piano.mk print-kit          # print the resolved Sm8750Platform kit
#   make -f scripts/piano/piano.mk clean-Common       # clean one module
#   make -f scripts/piano/piano.mk clean              # clean all outputs
#
# GNU make cannot reliably carry spaces in path-valued variables, so piano.mk derives
# DEVICE relative to the current directory (`scripts/piano/../..`) and refuses an absolute
# -f path.  Run it with `make -C "<repo>"`
# plus a relative -f, or from the repository root.  All shell use of the path must be
# double-quoted (module.mk does this).
#
# Defaults are a HOST smoke build (Apple clang, DEBUGUTIL_HOSTED).  A kernel build supplies
# its own flags/defines, e.g.:
#   make -f scripts/piano/piano.mk Common \
#     PIANO_CFLAGS="-O2 -g -fno-common -Wall -Wextra -Werror -target arm64e-apple-darwin" \
#     PIANO_DEFINES="KERNEL DEBUG" CXX="xcrun clang++"
# macOS GNU Make 3.81 compatible.

SHELL := /bin/bash
.DEFAULT_GOAL := all

_MK_DIR := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))

ifneq ($(findstring , ,$(_MK_DIR)),)
$(error piano.mk: the makefile path contains a space; run `make -f scripts/piano/piano.mk` from the repository root instead of passing an absolute -f path)
endif

ifeq ($(wildcard $(_MK_DIR)/../../board.toml),)
$(error piano.mk: run from the device repository root (expected scripts/piano/piano.mk and board.toml; cwd is $(CURDIR)))
endif

DEVICE ?= $(_MK_DIR)/../..

PYTHON   ?= python3
OUT_ROOT ?= $(DEVICE)/out
OUT_DIR  ?= $(OUT_ROOT)/piano
OBJ_ROOT ?= $(OUT_DIR)/obj
export OUT_ROOT OUT_DIR OBJ_ROOT

# Direct compiler driver (host build by default; override PIANO_CFLAGS / PIANO_DEFINES for kernel).
ifeq ($(origin CC),default)
CC := clang
endif
ifeq ($(origin CXX),default)
CXX := clang++
endif
AR    ?= ar
NM    ?= nm
OTOOL ?= otool

PIANO_CFLAGS   ?= -O2 -g -fno-common -Wall -Wextra -Werror -Wframe-larger-than=2048
PIANO_CXXFLAGS ?= $(PIANO_CFLAGS) -fno-exceptions -fno-rtti
PIANO_DEFINES  ?= DEBUGUTIL_HOSTED

BUILD_MODULE := $(_MK_DIR)/module.mk
ARCHIVE_GATE ?= $(_MK_DIR)/archive-gate.sh
export UNIXNU_DEVICE := $(DEVICE)

# Active OS profile from board.toml [board].os_profile (e.g. macos-27.3-26C5035r).
OS_PROFILE ?= $(shell $(PYTHON) -c "import tomllib, pathlib; print(tomllib.loads(pathlib.Path(r'$(DEVICE)/board.toml').read_text(encoding='utf-8'))['board']['os_profile'])")

# ---- SM8750 platform kit resolution ------------------------------------------------------
# Priority: fetched feed checkout under out/feeds, then the pinned README/reference checkout
# under ../refs (offline bring-up only; never written).  The kit is required by the Qcom/Board
# modules, not by Common/OsProfile, so a missing kit is reported by `list`/`print-kit` and
# only fails when a module actually needs it.
_SM8750_CANDIDATES := \
	$(wildcard $(OUT_ROOT)/feeds/*/kits/Sm8750Platform) \
	$(wildcard $(DEVICE)/out/feeds/*/kits/Sm8750Platform) \
	$(wildcard $(DEVICE)/../refs/gpu-qcom/UniXNU-sm8750-common/kits/Sm8750Platform)
SM8750_KIT ?= $(firstword $(_SM8750_CANDIDATES))
export SM8750_KIT

# ---- module registration -----------------------------------------------------------------
ALL_MODULES :=

ifneq ($(wildcard $(DEVICE)/package/core/Common/build.mk),)
include $(DEVICE)/package/core/Common/build.mk
else
$(error piano.mk: missing package/core/Common/build.mk)
endif

ifneq ($(wildcard $(DEVICE)/package/core/OsProfile/build.mk),)
include $(DEVICE)/package/core/OsProfile/build.mk
else
$(error piano.mk: missing package/core/OsProfile/build.mk)
endif

# Qcom (soc, L1) and Board (core, L2) are registered when their build.mk exists; they are
# created by parallel work and are not required to build L0/L0.5.
ifneq ($(wildcard $(DEVICE)/package/soc/Qcom/build.mk),)
include $(DEVICE)/package/soc/Qcom/build.mk
else
$(info piano.mk: package/soc/Qcom/build.mk not present yet; Qcom not registered)
endif

ifneq ($(wildcard $(DEVICE)/package/core/Board/build.mk),)
include $(DEVICE)/package/core/Board/build.mk
else
$(info piano.mk: package/core/Board/build.mk not present yet; Board not registered)
endif

# Auto-register optional L2.5 Contracts, L3 drivers/* and L4 services/* modules.  Drivers and
# services may be 1-level (<layer>/<Mod>/build.mk) or 2-level (<layer>/<category>/<Mod>/build.mk).
$(foreach mk,$(sort $(wildcard $(DEVICE)/package/core/Contracts/build.mk) $(wildcard $(DEVICE)/package/drivers/*/build.mk) $(wildcard $(DEVICE)/package/drivers/*/*/build.mk) $(wildcard $(DEVICE)/package/services/*/build.mk) $(wildcard $(DEVICE)/package/services/*/*/build.mk)),$(eval include $(mk)))

# Wire cross-module DEPS after all build.mk files are registered (order-independent).
define _wire_deps
$(foreach d,$(DEPS_$(1)),$(if $(ARCHIVE_$(d)),,$(error module '$(1)' depends on missing/disabled module '$(d)')))
$(if $(OBJS_$(1)),$(OBJS_$(1)): | $(foreach d,$(DEPS_$(1)),$(ARCHIVE_$(d))))
$(ARCHIVE_$(1)): $(foreach d,$(DEPS_$(1)),$(ARCHIVE_$(d)))
endef
$(foreach m,$(ALL_MODULES),$(eval $(call _wire_deps,$(m))))

# ---- top-level targets -------------------------------------------------------------------
.PHONY: all list clean print-kit

all: $(foreach m,$(ALL_MODULES),$(ARCHIVE_$(m)))
	@echo "piano.mk: $(words $(ALL_MODULES)) module(s) ok ($(ALL_MODULES))"

list:
	@$(foreach m,$(ALL_MODULES),printf "%-14s -> %-44s deps=[%s]\n" "$(m)" "$(patsubst $(DEVICE)/%,%,$(ARCHIVE_$(m)))" "$(DEPS_$(m))";)
	@printf "%-14s = %s\n" "OS_PROFILE" "$(OS_PROFILE)"
	@printf "%-14s = %s\n" "SM8750_KIT" "$(if $(SM8750_KIT),$(SM8750_KIT),<not found>)"

# Print the resolved Sm8750Platform kit directory (fails if no candidate is available).
print-kit:
	@if [ -z "$(SM8750_KIT)" ]; then \
	  echo "piano.mk: Sm8750Platform kit not found (looked in $(OUT_ROOT)/feeds, $(DEVICE)/out/feeds, ../refs/gpu-qcom)" >&2; exit 1; \
	fi
	@echo "$(SM8750_KIT)"

clean:
	@rm -rf "$(OUT_DIR)"
	@echo "  CLEAN $(OUT_DIR)"
