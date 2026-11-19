# MiniShell - build with `make`, test with `make test`.

NAME     := minishell
CC       ?= gcc
CFLAGS   ?= -Wall -Wextra -std=gnu11 -O2 -g
CPPFLAGS += -Iinclude -D_GNU_SOURCE
LDLIBS   :=

SRC := $(wildcard src/*.c)
OBJ := $(SRC:src/%.c=build/%.o)

# GNU readline (Tab completion + arrow-key history) is used automatically when
# it is installed (Ubuntu/WSL: sudo apt install libreadline-dev).
# Force it with `make READLINE=1` or turn it off with `make READLINE=0`.
ifndef READLINE
READLINE := $(shell echo 'int main(void){rl_replace_line("",0);return 0;}' | \
              $(CC) -x c -include stdio.h -include readline/readline.h - \
              -lreadline -o /dev/null >/dev/null 2>&1 && echo 1 || echo 0)
endif

ifeq ($(READLINE),1)
CPPFLAGS += -DUSE_READLINE
LDLIBS   += -lreadline
endif

.PHONY: all clean fclean re test valgrind run

all: $(NAME)
	@echo "Built ./$(NAME) (readline: $(READLINE))"

$(NAME): $(OBJ)
	$(CC) $(CFLAGS) $(OBJ) -o $@ $(LDLIBS)

build/%.o: src/%.c include/minishell.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build:
	mkdir -p build

run: $(NAME)
	./$(NAME)

test: $(NAME)
	bash tests/run_tests.sh ./$(NAME)

valgrind: $(NAME)
	valgrind --leak-check=full --show-leak-kinds=definite,indirect \
	         --errors-for-leak-kinds=definite,indirect --error-exitcode=1 \
	         ./$(NAME) tests/valgrind_script.msh

clean:
	rm -rf build

fclean: clean
	rm -f $(NAME)

re: fclean all
