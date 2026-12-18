# qemu-guest-agent for AIX 7.3 on POWER (dompteur's aix73, a pseries), built on AIX.
#
#   make                  the agent, with gcc from the AIX Toolbox (dnf install gcc make)
#   make CC=xlc CFLAGS='-q64 -O2'      or IBM's XL C / Open XL C (ibm-clang: CFLAGS='-m64 -O2')
#   make test             --self-test, then tests/stdio.sh
#   make install          the binary in /usr/sbin and its /etc/inittab entry (--install)
#
# Plain make: AIX's own make reads it as well as GNU make. The sources are C89 with `long long`.
# The host tests are tests/Makefile (GNU make, Linux or macOS), which builds the portable part.

CC      = gcc
CFLAGS  = -maix64 -O2 -Wall -W
LDFLAGS = -maix64
LIBS    = -lperfstat

OBJS = main.o selftest.o install.o \
       core/util.o core/json.o core/base64.o core/dispatch.o \
       commands/protocol.o commands/file.o commands/exec.o commands/system.o commands/hw.o \
       commands/freeze.o commands/ssh.o commands/user.o commands/stat.o \
       transport/tty.o transport/serve.o

all: qemu-guest-agent

qemu-guest-agent: $(OBJS)
	$(CC) $(LDFLAGS) -o $@ $(OBJS) $(LIBS)

.c.o:
	$(CC) $(CFLAGS) -c -o $@ $<

$(OBJS): core/dispatch.h core/json.h core/util.h core/base64.h install.h selftest.h \
         transport/serve.h transport/tty.h

test: qemu-guest-agent
	./qemu-guest-agent --self-test
	sh tests/stdio.sh ./qemu-guest-agent

install: qemu-guest-agent
	./qemu-guest-agent --install

clean:
	rm -f qemu-guest-agent $(OBJS)
	rm -rf build

.PHONY: all test install clean
