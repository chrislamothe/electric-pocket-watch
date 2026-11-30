# Host tests for the clock model (no ESP-IDF). Run: make -C tests/host
CFLAGS ?= -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined
SRC := ../../main/clock_model.c test_clock_model.c

test: test_clock_model
	./test_clock_model

test_clock_model: $(SRC) ../../main/clock_model.h
	$(CC) $(CFLAGS) -I../../main $(SRC) -lm -o $@

clean:
	rm -f test_clock_model

.PHONY: test clean
