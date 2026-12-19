# qemu-guest-agent for HP-UX 11i v3 (PA-RISC). Build inside the guest with HP-UX's make.
#
#   make             /var/tmp/qemu-guest-agent.obj/qemu-guest-agent
#   make test        the self-test and the stdin/stdout framing test
#   make install     as root: the binary, /sbin/init.d script, rc links and rc.config.d file
#   make depot       the SD-UX depot, as ci/build-package.sh makes it
#
# The compiler is gcc 4.2.3 from the HP-UX Porting and Archive Centre (gcc-4.2.3-hppa_32-11.31.depot,
# with its run-time depots: README.md lists them), installed in /usr/local. HP C (C-ANSI-C, from the
# Application Software DVD) needs that DVD's codeword, and has never built this; it would be
#   make CC=/opt/ansic/bin/cc CFLAGS="-Ae +DA2.0 -O -D_FILE_OFFSET_BITS=64"
# The bundled /usr/ccs/bin/cc is K&R only and cannot build this.
# Source is C89 plus `long long`; keep it so. Objects go to /var/tmp, which a boot keeps.

CC     = /usr/local/bin/gcc
CFLAGS = -O2 -Wall -Wextra -Wno-unused-parameter -D_FILE_OFFSET_BITS=64
OBJDIR = /var/tmp/qemu-guest-agent.obj
BIN    = $(OBJDIR)/qemu-guest-agent
HDRS   = install.h selftest.h core/util.h core/json.h core/base64.h core/dispatch.h transport/tty.h transport/serve.h transport/logstream.h
OBJS   = $(OBJDIR)/main.o $(OBJDIR)/selftest.o $(OBJDIR)/install.o $(OBJDIR)/util.o $(OBJDIR)/json.o $(OBJDIR)/base64.o $(OBJDIR)/dispatch.o $(OBJDIR)/protocol.o $(OBJDIR)/file.o $(OBJDIR)/exec.o $(OBJDIR)/system.o $(OBJDIR)/hw.o $(OBJDIR)/freeze.o $(OBJDIR)/ssh.o $(OBJDIR)/user.o $(OBJDIR)/stat.o $(OBJDIR)/netstat.o $(OBJDIR)/tty.o $(OBJDIR)/serve.o $(OBJDIR)/logstream.o

all: $(BIN)

$(BIN): $(OBJDIR)/.dir $(OBJS)
	$(CC) $(CFLAGS) -o $(BIN) $(OBJS)

$(OBJDIR)/.dir:
	mkdir -p $(OBJDIR)
	touch $(OBJDIR)/.dir

$(OBJS): $(OBJDIR)/.dir $(HDRS)

$(OBJDIR)/main.o: main.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/main.o main.c

$(OBJDIR)/selftest.o: selftest.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/selftest.o selftest.c

$(OBJDIR)/install.o: install.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/install.o install.c

$(OBJDIR)/util.o: core/util.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/util.o core/util.c

$(OBJDIR)/json.o: core/json.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/json.o core/json.c

$(OBJDIR)/base64.o: core/base64.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/base64.o core/base64.c

$(OBJDIR)/dispatch.o: core/dispatch.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/dispatch.o core/dispatch.c

$(OBJDIR)/protocol.o: commands/protocol.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/protocol.o commands/protocol.c

$(OBJDIR)/file.o: commands/file.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/file.o commands/file.c

$(OBJDIR)/exec.o: commands/exec.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/exec.o commands/exec.c

$(OBJDIR)/system.o: commands/system.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/system.o commands/system.c

$(OBJDIR)/hw.o: commands/hw.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/hw.o commands/hw.c

$(OBJDIR)/freeze.o: commands/freeze.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/freeze.o commands/freeze.c

$(OBJDIR)/ssh.o: commands/ssh.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/ssh.o commands/ssh.c

$(OBJDIR)/user.o: commands/user.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/user.o commands/user.c

$(OBJDIR)/stat.o: commands/stat.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/stat.o commands/stat.c

$(OBJDIR)/netstat.o: commands/netstat.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/netstat.o commands/netstat.c

$(OBJDIR)/tty.o: transport/tty.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/tty.o transport/tty.c

$(OBJDIR)/serve.o: transport/serve.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/serve.o transport/serve.c

$(OBJDIR)/logstream.o: transport/logstream.c
	$(CC) $(CFLAGS) -c -o $(OBJDIR)/logstream.o transport/logstream.c

test: $(BIN)
	$(BIN) --self-test
	sh tests/stdio.sh $(BIN)

install: $(BIN)
	$(BIN) --install

depot: $(BIN)
	sh ci/build-package.sh $(OBJDIR)/out $(BIN)

clean:
	rm -rf $(OBJDIR)

.PHONY: all test install depot clean
