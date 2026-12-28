# Host tests for the clock model, network time, battery and favorite faces (no ESP-IDF). Run: make -C tests/host
CFLAGS ?= -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined
SRC := ../../main/clock_model.c test_clock_model.c

test: test_clock_model test_faces_fav test_ntp test_battlog_run test_battery_model
	./test_clock_model
	./test_faces_fav
	./test_ntp
	./test_battlog_run
	./test_battery_model

test_clock_model: $(SRC) ../../main/clock_model.h
	$(CC) $(CFLAGS) -I../../main $(SRC) -lm -o $@

test_faces_fav: test_faces_fav.c ../../main/faces_fav.h
	$(CC) $(CFLAGS) -I../../main test_faces_fav.c -o $@

test_ntp: ../../main/ntp.c ../../main/ntp.h test_ntp.c
	$(CC) $(CFLAGS) -D_GNU_SOURCE -I../../main -Ishim ../../main/ntp.c test_ntp.c -lpthread -o $@

test_battlog_run: test_battlog_run.c ../../main/battlog_run.h
	$(CC) $(CFLAGS) -I../../main test_battlog_run.c -o $@

test_battery_model: test_battery_model.c ../../main/battery_model.c ../../main/battery_model.h ../../main/battlog_run.h
	$(CC) $(CFLAGS) -I../../main test_battery_model.c ../../main/battery_model.c -lm -o $@

clean:
	rm -f test_clock_model test_faces_fav test_ntp test_battlog_run test_battery_model

.PHONY: test clean
