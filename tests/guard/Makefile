# -O0: the tests use setjmp/longjmp
CORE = ../../components/tile_guard

test: test_guard
	./test_guard

test_guard: test_guard.c $(CORE)/guard_core.c $(CORE)/guard_core.h
	$(CC) -O0 -Wall -I$(CORE) -o $@ test_guard.c $(CORE)/guard_core.c

clean:
	rm -f test_guard

.PHONY: test clean
