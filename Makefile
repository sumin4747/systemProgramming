CC     = gcc
CFLAGS = -Wall -Wextra -g

TARGETS = bin/svc_daemon bin/svcctl bin/dummy_ok bin/dummy_crash

all: $(TARGETS)

bin:
	mkdir -p bin logs run

bin/svc_daemon: src/daemon.c src/config.c src/proc.c src/logger.c src/common.h src/config.h src/proc.h src/logger.h | bin
	$(CC) $(CFLAGS) -o $@ src/daemon.c src/config.c src/proc.c src/logger.c

bin/svcctl: src/cli.c src/common.h | bin
	$(CC) $(CFLAGS) -o $@ src/cli.c

bin/dummy_ok: dummy/dummy_ok.c | bin
	$(CC) $(CFLAGS) -o $@ dummy/dummy_ok.c

bin/dummy_crash: dummy/dummy_crash.c | bin
	$(CC) $(CFLAGS) -o $@ dummy/dummy_crash.c

clean:
	rm -f $(TARGETS) run/svc_daemon.sock

.PHONY: all clean