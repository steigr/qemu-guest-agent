# Host tests of both agents' portable code, built for the build host with the sanitizers and
# warnings as errors. CI (.forgejo/workflows/ci.yml) runs them with COVERAGE=1 and collects the
# coverage with gcovr.
#
#   make -C tests              build and run every host test
#   make -C tests COVERAGE=1   the same, instrumented for gcov (GCC); then, from the root,
#                              gcovr --root . --exclude 'tests/' --exclude '.*/selftest.c' --txt
#   make -C tests clean
#
# For each agent (irix, macos), two programs:
#
#   test_agent   agent/test_agent.c: the agent's own selftest.c, but for its checks of what only
#                a guest has, and the cases it leaves out
#   qga-host     the agent itself, main.c and all, as cli.sh runs it: stdin/stdout framing (the
#                agent's tests/stdio.sh), options, the stat applet, the serve loop
#
# and for hpux, one:
#
#   test_hpux    agent/test_hpux.c: guest-request-part and its checksums, on a channel that loses
#                bytes as HP-UX's serial port does; the rest of the HP-UX agent is tested by its
#                --self-test in the guest
#
# and publish: ci/publish-package.sh against tests/ci/registry.py, a stand-in for Forgejo's
# generic package registry (a published version is not replaced).
#
# All are built from the agent's portable sources; the guest-only ones (hw, system, freeze, user,
# install, vsock) are stood in for by agent/guest_<agent>.c and are tested in the guests. The
# tests live outside irix/ and macos/ so that changing them does not start the guest workflows,
# which build and publish an agent on every change to its directory.

ROOT	:= $(abspath ..)
TESTS	:= $(ROOT)/tests
CC	?= cc
CFLAGS	?= -std=c99 -Wall -Wextra -Werror -g -O1 -fsanitize=address,undefined
ifeq ($(COVERAGE),1)
CFLAGS	+= --coverage -fprofile-abs-path -O0
endif
CPPFLAGS += -D_DEFAULT_SOURCE
OUT	?= $(ROOT)/build/host

PORTABLE = core/util.c core/json.c core/base64.c core/dispatch.c \
	   commands/protocol.c commands/file.c commands/exec.c commands/ssh.c commands/stat.c \
	   transport/logstream.c
SERVE	 = main.c selftest.c transport/serve.c transport/tty.c

IRIX_SRCS  = $(addprefix $(ROOT)/irix/,$(PORTABLE) commands/pty.c commands/listeners.c)
MACOS_SRCS = $(addprefix $(ROOT)/macos/,$(PORTABLE) commands/netstat.c)
HPUX_SRCS  = $(addprefix $(ROOT)/hpux/,core/util.c core/json.c core/base64.c core/dispatch.c \
	     commands/protocol.c commands/file.c)

test: irix macos hpux publish

irix: $(OUT)/irix/test_agent $(OUT)/irix/qga-host
	cd $(OUT)/irix && ./test_agent
	sh $(TESTS)/agent/cli.sh irix $(OUT)/irix/qga-host

macos: $(OUT)/macos/test_agent $(OUT)/macos/qga-host
	cd $(OUT)/macos && ./test_agent
	sh $(TESTS)/agent/cli.sh macos $(OUT)/macos/qga-host

$(OUT)/irix/test_agent: $(TESTS)/agent/test_agent.c $(TESTS)/agent/guest_irix.c $(IRIX_SRCS) $(ROOT)/irix/selftest.c
	mkdir -p $(OUT)/irix
	$(CC) $(CFLAGS) $(CPPFLAGS) -DAGENT_IRIX -iquote $(ROOT)/irix -o $@ \
		$(TESTS)/agent/test_agent.c $(TESTS)/agent/guest_irix.c $(IRIX_SRCS)

$(OUT)/irix/qga-host: $(TESTS)/agent/guest_irix.c $(IRIX_SRCS) $(addprefix $(ROOT)/irix/,$(SERVE))
	mkdir -p $(OUT)/irix
	$(CC) $(CFLAGS) $(CPPFLAGS) -iquote $(ROOT)/irix -o $@ \
		$(TESTS)/agent/guest_irix.c $(IRIX_SRCS) $(addprefix $(ROOT)/irix/,$(SERVE))

$(OUT)/macos/test_agent: $(TESTS)/agent/test_agent.c $(TESTS)/agent/guest_macos.c $(MACOS_SRCS) $(ROOT)/macos/selftest.c
	mkdir -p $(OUT)/macos
	$(CC) $(CFLAGS) $(CPPFLAGS) -DAGENT_MACOS -iquote $(ROOT)/macos -o $@ \
		$(TESTS)/agent/test_agent.c $(TESTS)/agent/guest_macos.c $(MACOS_SRCS)

$(OUT)/macos/qga-host: $(TESTS)/agent/guest_macos.c $(MACOS_SRCS) $(addprefix $(ROOT)/macos/,$(SERVE))
	mkdir -p $(OUT)/macos
	$(CC) $(CFLAGS) $(CPPFLAGS) -iquote $(ROOT)/macos -o $@ \
		$(TESTS)/agent/guest_macos.c $(MACOS_SRCS) $(addprefix $(ROOT)/macos/,$(SERVE))

hpux: $(OUT)/hpux/test_hpux
	cd $(OUT)/hpux && ./test_hpux

$(OUT)/hpux/test_hpux: $(TESTS)/agent/test_hpux.c $(HPUX_SRCS) $(wildcard $(ROOT)/hpux/core/*.h)
	mkdir -p $(OUT)/hpux
	$(CC) $(CFLAGS) $(CPPFLAGS) -iquote $(ROOT)/hpux -o $@ $(TESTS)/agent/test_hpux.c $(HPUX_SRCS)

# ci/publish-package.sh against a stand-in for the registry (python3 and curl).
publish:
	sh $(TESTS)/ci/publish.sh

clean:
	rm -rf $(OUT)

.PHONY: test irix macos hpux publish clean
