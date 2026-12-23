CC ?= cc
CFLAGS := -O3 -Wall -Wextra -std=c11 -Icompiler

SRCS := compiler/velo_lexer.c compiler/velo_parser.c compiler/velo_sema.c \
        compiler/velo_codegen_c.c compiler/velo_codegen_js.c \
        compiler/velo_legacy.c compiler/velo_cli.c compiler/velo_mesh.c runtime/cJSON.c

.PHONY: all clean test

all: bin/veloc

bin/veloc: $(SRCS) compiler/velo_ast.h compiler/velo_android.h runtime/cJSON.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $(SRCS) -lm -o bin/veloc

test: bin/veloc
	./tests/run_tests.sh

clean:
	rm -rf bin/veloc gen/vl_user_app.h
