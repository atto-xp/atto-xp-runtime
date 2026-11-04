CC ?= cc
CFLAGS ?= -std=c11 -O1 -g -Wall -Wextra -Werror -pedantic
.PHONY: test asan clean
test:
	mkdir -p .build
	$(CC) $(CFLAGS) -UNDEBUG -pthread native/attoxp_handle_table.c tests/handle_table_test.c -o .build/handle_table_test
	.build/handle_table_test
	$(CC) $(CFLAGS) -UNDEBUG -pthread native/attoxp_handle_table.c tests/handle_revoke_test.c -o .build/handle_revoke_test
	.build/handle_revoke_test
asan:
	$(MAKE) test CFLAGS="$(CFLAGS) -fsanitize=address,undefined -fno-omit-frame-pointer"
clean:
	rm -rf .build
