# Host tests for the clock model and the favorite faces (no ESP-IDF). Run: make -C tests/host
CFLAGS ?= -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined
SRC := ../../main/clock_model.c test_clock_model.c

test: test_clock_model test_faces_fav
	./test_clock_model
	./test_faces_fav

test_clock_model: $(SRC) ../../main/clock_model.h
	$(CC) $(CFLAGS) -I../../main $(SRC) -lm -o $@

test_faces_fav: test_faces_fav.c ../../main/faces_fav.h
	$(CC) $(CFLAGS) -I../../main test_faces_fav.c -o $@

clean:
	rm -f test_clock_model test_faces_fav

.PHONY: test clean
