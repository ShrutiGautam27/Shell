# MiniShell — a Unix shell written in C

A small but complete Unix shell built from scratch with `fork()`, `execvp()`, `waitpid()`, `pipe()`, `dup2()` and POSIX signals. It supports pipes, I/O redirection, background jobs with job control, history, wildcards, environment variables and Tab completion.

![language](https://img.shields.io/badge/language-C11-blue) ![platform](https://img.shields.io/badge/platform-Linux%20%7C%20WSL-lightgrey) ![license](https://img.shields.io/badge/license-MIT-green) ![tests](https://img.shields.io/badge/tests-53%2F53%20passing-brightgreen) ![valgrind](https://img.shields.io/badge/valgrind-0%20leaks-brightgreen)

**Tested with 53 integration tests · Valgrind clean (0 leaks, 0 errors)**

```text
minishell:~/projects$ ls src | grep '\.c$' | wc -l
9
minishell:~/projects$ sleep 30 &
[1] 4821
minishell:~/projects$ jobs
[1]+  Running                sleep 30 &
minishell:~/projects$ cat < notes.txt | sort > sorted.txt && echo done
done
```

## Features

### Core
| Feature | Example |
|---|---|
| Prompt loop that reads, parses and runs commands | `ls -la`, `cat file` |
| Process creation with `fork()` / `execvp()` / `waitpid()` | any external program |
| Built-ins `cd`, `pwd`, `exit`, `history` | `cd -`, `cd ~`, `exit 3`, `history 10` |
| I/O redirection with `dup2()` | `>`, `>>`, `<`, `2>`, `2>>`, `2>&1` |
| Pipes of any length | `ls \| grep .c \| wc -l` |
| Ctrl+C handling (the shell itself never dies) | interrupts only the running command |

### Extra
| Feature | Example |
|---|---|
| Background jobs and job control | `sleep 10 &`, `jobs`, `fg %1`, `bg`, `wait`, Ctrl+Z |
| Tab completion and arrow-key history (GNU readline) | `gr<Tab>` → `grep` |
| Environment variables | `$HOME`, `${PATH}`, `$?`, `$$`, `export`, `unset` |
| Command lists | `a ; b`, `a && b`, `a \|\| b` |
| Quoting and escapes | `'single'`, `"double $VAR"`, `\ ` |
| Wildcards | `*.c`, `file?.txt`, `[ab]*` |
| History expansion | `!!`, `!3`, `!-2`, `!git` |
| History saved between sessions | `~/.minishell_history` |
| Tilde and comments | `cd ~/code  # go home` |
| Script and one-shot modes | `./minishell script.msh`, `./minishell -c "ls \| wc -l"` |
| Coloured prompt with the last exit code | `minishell:~/src [1]$` |

## Build and run

The shell uses POSIX system calls, so it runs on **Linux, WSL or macOS** (not native Windows).

On Windows, install WSL first (PowerShell as admin: `wsl --install`, then restart), then in Ubuntu:

```bash
sudo apt update && sudo apt install build-essential libreadline-dev valgrind gdb
```

```bash
cd /mnt/c/Users/<you>/Desktop/PROJECTS/shell
```

```bash
make
```

```bash
./minishell
```

`make` turns on GNU readline when `libreadline-dev` is installed (Tab completion + arrow keys). Without it the shell still works with a plain line reader. You can force it with `make READLINE=1` or `make READLINE=0`.

| Command | What it does |
|---|---|
| `make` | build `./minishell` |
| `make test` | run the integration tests |
| `make valgrind` | run a script under Valgrind and fail on leaks |
| `make clean` / `make re` | remove build files / rebuild |

## Architecture

```
            ┌──────────────┐   tokens   ┌──────────────┐  pipelines  ┌──────────────┐
 input ───► │  lexer.c     │ ─────────► │  parser.c    │ ──────────► │ executor.c   │
 line       │ quotes, $VAR │            │ | < > >> 2>  │             │ fork / exec  │
            │ ~, globs     │            │ ; && || &    │             │ pipe / dup2  │
            └──────────────┘            └──────────────┘             └──────┬───────┘
                                                                            │
          ┌──────────────┐   ┌──────────────┐   ┌──────────────┐   ┌───────▼──────┐
          │ history.c    │   │ signals.c    │   │ builtins.c   │   │ jobs.c       │
          │ !! !n, file  │   │ SIGINT/CHLD  │   │ cd pwd exit… │   │ job table,   │
          └──────────────┘   └──────────────┘   └──────────────┘   │ fg/bg, reap  │
                                                                   └──────────────┘
```

| File | Responsibility |
|---|---|
| `src/shell.c` | `main()`, prompt, read loop, splits a line at `;` `&&` `\|\|` `&` |
| `src/lexer.c` | tokenizer: operators, quotes, escapes, `$VAR`, `~`, comments |
| `src/parser.c` | builds commands, pipelines and redirections; glob expansion; syntax errors |
| `src/executor.c` | forks one child per command, wires pipes with `dup2()`, runs built-ins in the shell process |
| `src/builtins.c` | `cd pwd echo exit history export unset jobs fg bg wait help` |
| `src/jobs.c` | job table, process groups, foreground/background, reaping zombies |
| `src/signals.c` | `SIGINT` (Ctrl+C) and `SIGCHLD` handlers, defaults for children |
| `src/history.c` | history list, `~/.minishell_history`, `!` expansion |
| `src/completion.c` | Tab completion of commands from `$PATH` (readline builds) |
| `tests/run_tests.sh` | integration tests that compare the shell's output |

### How a pipeline runs

For `ls | grep c | wc -l`:

1. The parser builds three `command_t` structs linked in one `pipeline_t`.
2. For every command except the last, the executor calls `pipe()`.
3. It `fork()`s a child per command. The child `dup2()`s the previous pipe's read end onto stdin and the new pipe's write end onto stdout, closes the unused ends, applies redirections, and calls `execvp()`.
4. The parent closes its copies of the pipe ends (otherwise `wc` would never see end of file) and waits for every child with `waitpid()`.

### Why `cd` must be a built-in

`chdir()` changes the directory of the process that calls it. If `cd` ran in a forked child, only the child would move and the shell would stay where it was. So `cd`, `exit`, `export` and `unset` run inside the shell process. When a built-in is part of a pipeline (`echo hi | tr a-z A-Z`) it runs in a child like any other command.

### Signals and job control

* In interactive mode each pipeline gets its own **process group** and is given the terminal with `tcsetpgrp()`. Ctrl+C (`SIGINT`) and Ctrl+Z (`SIGTSTP`) go to the job, not to the shell.
* At the prompt, Ctrl+C discards the current line and shows a new prompt.
* The `SIGCHLD` handler only sets a flag. Before every prompt the shell calls `waitpid(-1, …, WNOHANG)` to collect finished background jobs, so there are no zombie processes. Finished jobs are reported as `[1]+ Done …`.
* `fg` gives a job the terminal and sends `SIGCONT`. `bg` sends `SIGCONT` without giving it the terminal.

## Testing

```bash
make test
```

The test script feeds commands to the shell and checks stdout, stderr and the exit code. It covers quoting, variables, built-ins, every redirection, pipes, `&&`/`||`, wildcards, error messages, background jobs, `-c` mode and script mode.

**Results:** `Passed: 53   Failed: 0`. Interactive behaviour (Ctrl+C, Ctrl+Z with `jobs`/`fg`, Tab completion, arrow-key history) was checked by hand.

Memory is checked with Valgrind:

```bash
make valgrind
```

Debug with GDB:

```bash
make CFLAGS="-Wall -Wextra -std=gnu11 -O0 -g3" re && gdb ./minishell
```

## Limitations

These are deliberately out of scope:

* no here-documents (`<<`), subshells `( … )` or command substitution `$(…)`
* variable values are not word-split (`$CMD` with spaces stays one argument)
* no `if` / `for` / `while` scripting

## Future work

* here-documents and `$(command)` substitution
* aliases and a `~/.minishellrc` start-up file
* `>&` / `&>` and arbitrary file-descriptor redirection (`3>file`)
* control-flow keywords (`if`, `while`, `for`)

## License

MIT, see [LICENSE](LICENSE).
