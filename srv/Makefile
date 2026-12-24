# NibLink, HP side: the NIBLINK libraries (niblink*.lib) and the code objects the PC sends
# (obj/*.hex). Needs the HP tools on PATH (sasm, rplcomp, makerom; SASM= RPLCOMP= MAKEROM= for
# other names), SUPROMENTR = their SupRomEntr.a, python3 and a POSIX shell.
#   make SUPROMENTR=/path/to/SupRomEntr.a          everything, in place
#   make O=/tmp/out ...                            the same files under /tmp/out instead
# Models: gx (HP48GX), sx (HP48SX), 49 (HP49G), gxl (HP48GX light, .hpmodels).
-include local.mk     # own settings (not in git), e.g. PATH, SUPROMENTR
O     ?= .
BUILD  = $(CURDIR)/build
OUT    = $(abspath $(O))

# the code objects per model (source: obj/NAME.MODEL.s|a if there, else obj/NAME.s|a;
# .a = a machine-language body (hpcode), .s = System RPL (hpobj))
OBJ_gx = nlcopy nldbgs nlinst nlkerm nllib nlmodel nlord nlpeek nlpoke nlports nlpurge nlren \
         nlsend nlsize nltim nltxt nlvars
OBJ_sx = nlcopy nldbgs nlinst nlkerm nllib nlmodel nlord nlpeek nlpoke nlports nlpurge nlren \
         nlsize nltim nltxt nlvars
OBJ_49 = nldbgs nlinst nlkerm nlord nlpeek nlpoke nlports nlpurge nlren nlsend nlsize nltxt nlvars

HEX  = $(OBJ_gx:%=$(OUT)/obj/%.hex) $(OBJ_sx:%=$(OUT)/obj/%.sx.hex) $(OBJ_49:%=$(OUT)/obj/%.49.hex)
LIBS = $(OUT)/niblink.lib $(OUT)/niblink.sx.lib $(OUT)/niblink.49.lib $(OUT)/niblink.gxl.lib
OSRC = $(wildcard obj/*.s obj/*.a) .hpmodels
LSRC = niblink.s nlcore.a entries.a entries.sx.a entries.49.a .hpmodels

all: $(LIBS) $(HEX) $(OUT)/obj/nldbg.h

$(OUT)/obj:
	mkdir -p $@

# obj(NAME, MODEL, OUTFILE): the source by the rule above, built for MODEL
obj = cd obj && for s in $(1).$(2).s $(1).$(2).a $(1).s $(1).a; do [ -f $$s ] && break; done; \
	case $$s in *.a) t=hpcode;; *) t=hpobj;; esac; \
	$(BUILD)/$$t -m $(2) $$s > $(3).tmp && mv $(3).tmp $(3)

$(OUT)/obj/%.sx.hex: $(OSRC) | $(OUT)/obj
	$(call obj,$*,sx,$@)
$(OUT)/obj/%.49.hex: $(OSRC) | $(OUT)/obj
	$(call obj,$*,49,$@)
$(OUT)/obj/%.hex: $(OSRC) | $(OUT)/obj
	$(call obj,$*,gx,$@)

# the debugger engine's layout for the PC (app nl_dbg.c): obj/nldbg.offs over nldbgs' labels
$(OUT)/obj/nldbg.h: obj/nldbg.offs $(OSRC) | $(OUT)/obj
	cd obj && $(BUILD)/hpoffs nldbgs.s nldbg.offs gx sx 49 > $@.tmp && mv $@.tmp $@

$(OUT)/niblink.lib: $(LSRC) | $(OUT)/obj
	$(BUILD)/hplib -m gx niblink.s $@ NIBLINK NlCfg
$(OUT)/niblink.%.lib: $(LSRC) | $(OUT)/obj
	$(BUILD)/hplib -m $* niblink.s $@ NIBLINK NlCfg

.PHONY: all
