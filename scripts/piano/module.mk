# scripts/piano/module.mk — per-module rule generator for UniXNU-piano.
#
# Included at the bottom of package/<layer>/<Mod>/build.mk (layer in core / soc / drivers).
# Same variable protocol as the UniXNU module scheme (ARCHIVE, DEPS, SRCS, INCS, IQUOTES,
# FLAGS, DEFINES, PROBE_TYPES, EXPORTS, ...), with a direct clang/ar driver instead of a
# Python compiler wrapper.  Compatible with macOS GNU Make 3.81 (no undefine / != / .ONESHELL).
#
# IMPORTANT: GNU make cannot reliably handle spaces in path variables.  Invoke
# make from the repository root with a RELATIVE -f path:
#     make -f scripts/piano/piano.mk Common
# (piano.mk derives DEVICE relative to the current directory and rejects an absolute -f.)

_CUR_MK   := $(lastword $(filter-out %/module.mk,$(MAKEFILE_LIST)))
_MOD_DIR  := $(patsubst %/,%,$(dir $(_CUR_MK)))
_MOD      := $(notdir $(_MOD_DIR))
_LIB_BASE := lib$(patsubst _%,%,$(_MOD)).a

# Resolve output archive and per-module object staging directory.
_ARCHIVE  := $(if $(ARCHIVE),$(ARCHIVE),$(OUT_DIR)/$(_LIB_BASE))
_OBJ_DIR  := $(OBJ_ROOT)/$(_MOD)

ALL_MODULES       += $(_MOD)
ARCHIVE_$(_MOD)   := $(_ARCHIVE)
DEPS_$(_MOD)      := $(DEPS)
MOD_DIR_$(_MOD)   := $(_MOD_DIR)

# Resolve relative source/include paths against the module dir or the package layer roots.
define _resolve_src
$(if $(filter /%,$(1)),$(1),$(_MOD_DIR)/$(1))
endef

# Resolve an INCS/IQUOTES token.  Module-local paths win, then package-relative paths
# (core/..., soc/..., package/...), then bare module names under core/ or soc/.
# The drivers/ and services/ trees are deliberately NOT searched: an L3/L4 module must
# never pick up another driver or service through a bare token.
define _resolve_inc
$(if $(filter /%,$(1)),$(1),\
$(if $(wildcard $(_MOD_DIR)/$(1)),$(_MOD_DIR)/$(1),\
$(if $(wildcard $(DEVICE)/$(1)),$(DEVICE)/$(1),\
$(if $(wildcard $(DEVICE)/package/$(1)),$(DEVICE)/package/$(1),\
$(firstword $(wildcard $(DEVICE)/package/core/$(1) $(DEVICE)/package/soc/$(1)))))))
endef

define _kernel_obj_for_src
$(if $(filter /%,$(call _rel_src,$(1))),$(_OBJ_DIR)/.kernel/$(basename $(notdir $(1))).kobj.o,$(_OBJ_DIR)/.kernel/$(basename $(call _rel_src,$(1))).kobj.o)
endef

# Source path relative to the module directory, and its object path.  Internal source
# subdirectories are preserved (gmu/Init.cpp vs power/Init.cpp) so basenames never collide;
# an absolute source outside the module directory falls back to its basename.
define _rel_src
$(patsubst $(_MOD_DIR)/%,%,$(call _resolve_src,$(1)))
endef

define _obj_for_src
$(if $(filter /%,$(call _rel_src,$(1))),$(_OBJ_DIR)/$(basename $(notdir $(1))).o,$(_OBJ_DIR)/$(basename $(call _rel_src,$(1))).o)
endef

_INC_DIRS    := $(sort $(DEVICE)/package $(DEVICE)/package/core $(DEVICE)/package/soc \
                $(foreach d,$(INCS),$(call _resolve_inc,$(d))))

_IQUOTE_DIRS := $(sort $(DEVICE)/package/core/Common \
                $(foreach d,$(IQUOTES),$(call _resolve_inc,$(d))))

# ---- types.h probe rule (C11 and/or C++20) ------------------------------------------------
define _gen_types_probe
$(1): $(DEVICE)/package/core/Common/types.h
	@mkdir -p "$$(dir $$@)"
	@echo "  PROBE types.h ($(2))"
	@set -e; \
	for k in $$(echo "$(2)" | tr ',' ' '); do \
	  src="$$(dir $$@).types-probe.$$k.src"; \
	  printf '%s\n' '#include "types.h"' '#include <stddef.h>' \
	    'UINT32 piano_types_probe(UINT8 a, UINT16 b, UINT32 c, UINT64 d, INT8 e, INT16 f, INT32 g, INT64 h, BOOL i, CHAR8 j, ADDRESS k, BYTES l, OFFSET m) {' \
	    '    UINT32 t[2]; (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h;' \
	    '    (void)i; (void)j; (void)k; (void)l; (void)m;' \
	    '    return (UINT32)ARRAY_SIZE(t) + BIT(1) + MASK(0, 3);' \
	    '}' > "$$src"; \
	  case "$$k" in \
	    c) $(CC) -std=c11 -x c -fsyntax-only $(foreach q,$(_IQUOTE_DIRS),-iquote "$(q)") $(foreach i,$(_INC_DIRS),-I"$(i)") "$$src";; \
	    cxx) $(CXX) -std=c++20 -x c++ -fsyntax-only $(foreach q,$(_IQUOTE_DIRS),-iquote "$(q)") $(foreach i,$(_INC_DIRS),-I"$(i)") "$$src";; \
	    *) echo "module.mk: unknown PROBE_TYPES kind '$$k'" >&2; exit 1;; \
	  esac; \
	  rm -f "$$src"; \
	done
	@touch "$$@"
endef

_TYPES_STAMP :=
ifneq ($(PROBE_TYPES),)
_TYPES_STAMP := $(_OBJ_DIR)/.types-probe.ok
$(eval $(call _gen_types_probe,$(_TYPES_STAMP),$(PROBE_TYPES)))
endif
_PRE_COMPILE_DEPS := $(_TYPES_STAMP) $(COMPILE_DEPS)

# ---- compile rules ------------------------------------------------------------------------
_MOD_OBJS :=

define _gen_cc_rule
_MOD_OBJS += $(3)
$(3): $(2) $(4) | $(_OBJ_DIR)
	@mkdir -p "$$(dir $$@)"
	@echo "  $$(if $$(filter %.c,$(2)),CC  ,CXX ) [$(1)] $$(notdir $(2))"
	@$(if $(filter %.c,$(2)),$(CC) -std=c11 $(PIANO_CFLAGS),$(CXX) -std=c++20 $(PIANO_CXXFLAGS)) \
		$(foreach q,$(_IQUOTE_DIRS),-iquote "$(q)") \
		$(foreach i,$(_INC_DIRS),-I"$(i)") \
		$(FLAGS) $(FLAGS_$(basename $(notdir $(2)))) \
		$(foreach d,$(DEFINES),-D$(d)) $(foreach d,$(PIANO_DEFINES),-D$(d)) \
		-MMD -MF "$(3:.o=.d)" -MT "$(3)" -c "$(2)" -o "$(3)"
endef

$(foreach s,$(SRCS),$(eval $(call _gen_cc_rule,$(_MOD),$(call _resolve_src,$(s)),$(call _obj_for_src,$(s)),$(_PRE_COMPILE_DEPS))))
$(foreach s,$(CTOR_SRCS),$(eval $(call _gen_cc_rule,$(_MOD),$(call _resolve_src,$(s)),$(call _obj_for_src,$(s)),$(_PRE_COMPILE_DEPS))))
$(foreach s,$(STRIP_SRCS),$(eval $(call _gen_cc_rule,$(_MOD),$(call _resolve_src,$(s)),$(call _obj_for_src,$(s)),$(_PRE_COMPILE_DEPS))))
$(foreach s,$(UNCHECKED_SRCS),$(eval $(call _gen_cc_rule,$(_MOD),$(call _resolve_src,$(s)),$(call _obj_for_src,$(s)),$(_PRE_COMPILE_DEPS))))

# ---- kernel-source compile rules (KERNEL_SRCS) --------------------------------------------
# KERNEL_SRCS are the real-XNU IOKit TUs (xnu/<Driver>Xnu.cpp).  The host smoke build compiles
# each one against scripts/piano/mock_xnu into a separate .kobj.o under $(_OBJ_DIR)/.kernel
# (never added to lib<Mod>.a), then rejects static constructors with nm unless STAGE is late
# (Apple-parent subclasses whose constructors are stripped by build-piano-core.py).
_KERNEL_OBJS :=

ifneq ($(STAGE),late)
define _kernel_ctor_gate
	@if $(NM) -a "$(3)" 2>/dev/null | grep -Eq '__GLOBAL__sub_I|_GLOBAL__I_|___cxx_global_var_init'; then \
		echo "  GATE FAIL: $(1): $(2) has a static constructor" >&2; \
		$(NM) -a "$(3)" 2>/dev/null | grep -E '__GLOBAL__sub_I|_GLOBAL__I_|___cxx_global_var_init' >&2; \
		exit 1; \
	fi
endef
else
define _kernel_ctor_gate
	@:
endef
endif

define _gen_kernel_cc_rule
_KERNEL_OBJS += $(3)
$(3): $(2) $(4) | $(_OBJ_DIR)/.kernel
	@mkdir -p "$$(dir $$@)"
	@echo "  KEXT [$(1)] $$(notdir $(2))"
	@$(CXX) -std=c++20 $(PIANO_CXXFLAGS) \
		$(foreach q,$(_IQUOTE_DIRS),-iquote "$(q)") \
		$(foreach i,$(_INC_DIRS),-I"$(i)") \
		-I"$(DEVICE)/scripts/piano/mock_xnu" \
		$(FLAGS) $(FLAGS_$(basename $(notdir $(2)))) \
		$(foreach d,$(DEFINES),-D$(d)) $(foreach d,$(PIANO_DEFINES),-D$(d)) \
		-DPIANO_KERNEL_BUILD=1 \
		-MMD -MF "$(3:.o=.d)" -MT "$(3)" -c "$(2)" -o "$(3)"
$(_kernel_ctor_gate)
endef

$(foreach s,$(KERNEL_SRCS),$(eval $(call _gen_kernel_cc_rule,$(_MOD),$(call _resolve_src,$(s)),$(call _kernel_obj_for_src,$(s)),$(_PRE_COMPILE_DEPS))))

_MOD_OBJS    := $(PRE_OBJS) $(_MOD_OBJS) $(EXTRA_OBJS)
OBJS_$(_MOD) := $(_MOD_OBJS)

# ---- archive rule: ctor gate, then ar, then exported-symbol gate -------------------------
define _gen_archive_rule
$(2): $(3)
	@mkdir -p "$$(dir $$@)"
	@rm -f "$$@"
	@$(AR) rcs "$$@" $(3)
	@ALLOW_CTORS="$(ALLOW_CTORS)" "$(ARCHIVE_GATE)" "$(2)" "$(NM)" "$(OTOOL)" $(EXPORTS)
	@echo "  AR    [$(1)] $$(notdir $$@) ($$(words $(3)) objects)"
endef

$(eval $(call _gen_archive_rule,$(_MOD),$(_ARCHIVE),$(_MOD_OBJS)))

$(_OBJ_DIR)/.kernel: | $(_OBJ_DIR)
	@mkdir -p "$@"

$(_OBJ_DIR):
	@mkdir -p "$@"

-include $(wildcard $(_OBJ_DIR)/*.d) $(wildcard $(_OBJ_DIR)/*/*.d)
-include $(wildcard $(_OBJ_DIR)/.kernel/*.d) $(wildcard $(_OBJ_DIR)/.kernel/*/*.d) $(wildcard $(_OBJ_DIR)/.kernel/*/*/*.d)

.PHONY: $(_MOD) clean-$(_MOD)
$(_MOD): $(_ARCHIVE) $(_KERNEL_OBJS)
clean-$(_MOD):
	@rm -rf "$(_OBJ_DIR)" "$(_ARCHIVE)"
	@echo "  CLEAN $(_MOD)"

# Clear per-module variables before the next build.mk is included.
ARCHIVE              :=
DEPS                 :=
SRCS                 :=
CTOR_SRCS            :=
STAGE_SRCS           :=
STRIP_SRCS           :=
UNCHECKED_SRCS       :=
PRE_OBJS             :=
EXTRA_OBJS           :=
COMPILE_DEPS         :=
INCS                 :=
IQUOTES              :=
FLAGS                :=
NO_DEFAULT_FLAGS     :=
DEFINES              :=
PROBE_TYPES          :=
EXPECT_SLOTS         :=
EXPORTS              :=
OVERLAP_WITH         :=
KERNEL_SRCS          :=
STAGE                :=
