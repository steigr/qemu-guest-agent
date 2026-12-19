# Host tests of the AIX agent's portable code, built for the build host (Linux or macOS) with the
# sanitizers and warnings as errors. The AIX workflow (.forgejo/workflows/aix-qemu_guest_agent.yml)
# runs them on an ordinary runner, since there is no AIX runner.
#
#   make -C aix/tests              build and run them
#   make -C aix/tests COVERAGE=1   the same, instrumented for gcov
#   make -C aix/tests clean
#
#   test_host    tests/test_host.c: the agent's own selftest.c but for what only AIX has, and
#                guest-request-part and the log's pause beyond it
#   qga-host     the agent itself, main.c and all, as tests/stdio.sh runs it
#
# The guest-only sources (system, hw, freeze, user, install) are stood in for by guest_host.c and
# are tested on AIX by --self-test.

AIX	:= $(abspath ..)
CC	?= cc
CFLAGS	?= -std=c99 -Wall -Wextra -Werror -g -O1 -fsanitize=address,undefined
ifeq ($(COVERAGE),1)
CFLAGS	+= --coverage -fprofile-abs-path -O0
endif
CPPFLAGS += -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE
OUT	?= $(AIX)/build/host

PORTABLE = $(addprefix $(AIX)/,core/util.c core/json.c core/base64.c core/dispatch.c \
	   commands/protocol.c commands/file.c commands/exec.c commands/ssh.c commands/stat.c)
SERVE	 = $(addprefix $(AIX)/,main.c selftest.c transport/serve.c transport/tty.c)
HEADERS	 = $(wildcard $(AIX)/*.h $(AIX)/*/*.h)

test: $(OUT)/test_host $(OUT)/qga-host
	cd $(OUT) && ./test_host
	sh $(AIX)/tests/stdio.sh $(OUT)/qga-host

$(OUT)/test_host: test_host.c guest_host.c $(PORTABLE) $(AIX)/selftest.c $(HEADERS)
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(CPPFLAGS) -iquote $(AIX) -o $@ test_host.c guest_host.c $(PORTABLE)

$(OUT)/qga-host: guest_host.c $(PORTABLE) $(SERVE) $(HEADERS)
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(CPPFLAGS) -iquote $(AIX) -o $@ guest_host.c $(PORTABLE) $(SERVE)

clean:
	rm -rf $(OUT)

.PHONY: test clean
