# TinyShell

A small, fast Unix shell written in C (macOS/Linux) with syntax highlighting,
history autosuggestions, job control, themes, aliases, functions and plugins.

## Install

```bash
curl -sL https://raw.githubusercontent.com/TurkFork/tinyshell.1/main/install.sh | sh

# or build from source:
make && sudo make install
```

## Usage

```
tinyshell                     interactive shell
tinyshell -c 'cmd' [args]     run a command and exit
tinyshell script.sh [args]    run a script ($1, $2, ... are the args)
tinyshell --norc              skip ~/.tinyshellrc
```

Inside the shell, `help` lists builtins, and `help syntax`, `help keys` and
`help prompt` explain the rest.

## Features

### Interactive editing

- **Syntax highlighting** while you type: valid commands green, unknown ones red, plus strings, `$vars`, operators and comments
- **Autosuggestions** from history in grey: `→` or `Ctrl+E` accepts the suggestion, `Alt+→` accepts one word
- **History search**: `Ctrl+R` (incremental), and `↑`/`↓` show only entries that start with what you've typed
- **Tab completion** for commands, files (with escaping and quotes), `$VARIABLES`, `cd` (directories only), `set` options and `tsh` subcommands. It completes the common prefix, then lists the options in columns
- **Emacs keys**: `Ctrl+A/E/B/F/K/U/W/Y/T/L`, `Alt+B/F/D/Backspace`, `Alt+.` (last argument)
- **Multi-line input**: unclosed quotes and lines ending in `|`, `&&` or `\` continue on the next line; `Alt+Enter` inserts a newline; pasted text is kept intact
- `Ctrl+X Ctrl+E` opens the current line in `$EDITOR`

### Syntax

| | |
|---|---|
| `a \| b`, `a ; b`, `a && b`, `a \|\| b`, `a &`, `! a` | pipes and command lists |
| `( a; b )` | subshell |
| `> f`, `>> f`, `< f`, `2> f`, `2>&1`, `&> f`, `>\| f`, `<<< "text"` | redirection |
| `$VAR`, `${VAR:-default}`, `${VAR:=x}`, `${#VAR}`, `${VAR%.txt}` | variables |
| `$(command)`, `$((1 + 2 * x))` | command substitution, arithmetic |
| `*.c`, `file?.txt`, `[abc]*` | globbing |
| `~`, `"..."`, `'...'`, `\` | home directory, quoting |
| `$?`, `$$`, `$!`, `$#`, `$@`, `$0`–`$9` | special parameters |
| `!!`, `!$`, `!*`, `!42`, `!-2`, `!git` | history expansion |
| `FOO=bar cmd` | set a variable for one command |
| `time cmd` | time a command |
| `# comment` | comments |

### Job control

`Ctrl+Z` suspends the running job. Then:

- `jobs` lists jobs
- `fg %1` and `bg %1` resume a job in the foreground or background
- `wait` waits for background jobs
- `kill %1` signals a job

The shell reports finished background jobs before the next prompt.

### Builtins

`cd` (with `cd -` and `CDPATH`), `pushd`/`popd`/`dirs`, `pwd`, `echo` (`-n`, `-e`), `read`,
`export`, `unset`, `alias`/`unalias`, `function`/`unfunction`, `return`, `source`/`.`,
`eval`, `exec`, `builtin`, `type`, `history`, `jobs`, `fg`, `bg`, `wait`, `kill`, `set`,
`true`, `false`, `:`, `clear`, `exit`, `tsh`, `help`

When you mistype a command, the shell suggests the closest match: `gti: command not found (did you mean git?)`.

## Customizing

Run `tsh config` to edit `~/.tinyshellrc` (it's created if missing), or copy
[examples/tinyshellrc.basic](examples/tinyshellrc.basic).
The rc file is read by interactive shells; `tsh reload` re-runs it.

### Themes and prompts

```bash
tsh theme                  # preview every theme
tsh theme arrow --save     # switch, and save it to ~/.tinyshellrc
```

Themes: `default`, `minimal`, `arrow`, `lambda`, `blocks`, `time`, `retro`, `classic`.

To write your own prompt, set `TSH_PROMPT`:

```bash
export TSH_PROMPT='{bold blue}\w{reset}\( on {magenta}\g{reset}\)\( took {yellow}\d{reset}\) {status}❯{reset} '
```

| Escape | Meaning |
|---|---|
| `\u` `\h` `\H` | user, short host, full host |
| `\w` `\W` | directory (with `~`), directory name |
| `\$` `\?` `\n` | `$` (`#` for root), last exit code, newline |
| `\t` `\T` `\D` | time, `HH:MM`, date |
| `\s` | exit code, only when it failed |
| `\g` | git branch, only inside a repo |
| `\d` | last command's duration, only when slow (`TSH_DURATION_MIN`, default 2000 ms) |
| `\j` `\v` | job count, python venv / conda env (only when present) |
| `\( ... \)` | group that disappears when a conditional escape inside it is empty |
| `{spec}` | color: `{bold red}`, `{#ff8800}`, `{208}`, `{bg:blue white}`, `{reset}` |
| `{status}` | green after success, red after failure |

Related settings:

- `TSH_PROMPT2` sets the continuation prompt
- `TSH_PROMPT_DIRTRIM=3` shortens long paths

### Colors

`tsh colors` shows every color you can use and your current highlight settings.
Change them with these variables: `TSH_COLOR_CMD`, `TSH_COLOR_ERR`, `TSH_COLOR_STR`, `TSH_COLOR_VAR`,
`TSH_COLOR_OP`, `TSH_COLOR_COMMENT`, `TSH_COLOR_SUGGEST`, `TSH_COLOR_PROMPT_OK`, `TSH_COLOR_PROMPT_ERR`.
To turn colors off, set `NO_COLOR=1` or run `set color off`.

### Options

Run `set` to list the options, and `set NAME on|off` or `set -o NAME` / `set +o NAME` to change one.

| Option | Default | |
|---|---|---|
| `autocd` | on | type a directory name to `cd` into it |
| `highlight` | on | syntax highlighting |
| `autosuggest` | on | history suggestions |
| `histignorespace` | on | lines starting with a space aren't saved |
| `histdedup` | on | drop older duplicates from history |
| `notify` | on | report finished background jobs |
| `noclobber` | off | `>` won't overwrite files (`>\|` forces) |
| `errexit` (`-e`) | off | scripts stop at the first failing command |
| `xtrace` (`-x`) | off | print each command before it runs |
| `title` | off | show the directory in the terminal title |
| `color` | on | use colors |

### Aliases, functions and hooks

```bash
alias ll='ls -lah'
alias sudo='sudo '                       # trailing space: expand aliases after sudo
function mkcd 'mkdir -p "$1" && cd "$1"' # $1.., "$@", $# work inside functions
function precmd 'echo -n'                # runs before every prompt
function preexec 'echo "running: $1"'    # runs before every command
function chpwd 'ls'                      # runs after every cd
function command_not_found_handler 'echo "no $1 here"; return 127'
```

Functions take priority over builtins, so you can wrap them. Inside a wrapper,
use `builtin cd "$@"` to call the original.

### Other settings

| Variable | |
|---|---|
| `TSH_HISTFILE`, `TSH_HISTSIZE` | history file (default `~/.tinyshell_history`) and size (default 10000) |
| `TINYSHELL_RC` | use a different rc file |
| `TSH_PLUGIN_DIR` | plugin folder (default `~/.tinyshell/plugins`) |
| `TSH_PLUGIN_VERBOSE` | print a line for each plugin loaded at startup |

## `tsh` command

| Command | Action |
|---|---|
| `tsh version` | Show version |
| `tsh update` | Check GitHub releases for updates |
| `tsh theme [NAME [--save]]` | List, preview and switch themes |
| `tsh colors` | Show available colors and highlight settings |
| `tsh config` / `tsh reload` | Edit / re-run `~/.tinyshellrc` |
| `tsh history` | Show history |
| `tsh image <file>` | Show an image inline (iTerm2, WezTerm, VS Code) |
| `tsh plugin [list \| load <path>]` | Plugins |

## Plugins

Plugins are shared libraries in `~/.tinyshell/plugins` that export a
`tsh_plugin_t tinyshell_plugin` symbol (see [include/plugin.h](include/plugin.h)
and [examples/plugins/demo.c](examples/plugins/demo.c)). Build the demo with `make plugins`.

## Prebuilt binaries

| Platform | Path |
|---|---|
| macOS Apple Silicon | `builds/tinyshell-darwin-arm64` |
| macOS Intel | `builds/tinyshell-darwin-amd64` |
| Linux x86_64 | `builds/tinyshell-linux-amd64` |
| Linux ARM64 | `builds/tinyshell-linux-arm64` |
| Linux ARMv7 | `builds/tinyshell-linux-armv7` |

All Linux binaries are statically linked against musl, so they run on any Linux with no dependencies.

Run `./cross_build.sh` to rebuild all targets. The Linux targets need the musl cross-compilers: `brew install FiloSottile/musl-cross/musl-cross`.

## Development

```
make            build ./tinyshell
make test       run tests/run.sh
make plugins    build the demo plugin
```

```
├── include/          headers
├── src/
│   ├── main.c        startup, options, read-eval loop
│   ├── shell.c       ; && || &, aliases, functions, scripts, $(...)
│   ├── parser.c      words, quoting, expansions, globs, redirections
│   ├── executor.c    pipelines, redirects, running commands
│   ├── jobs.c        job table and job control (jobs, fg, bg, wait, kill)
│   ├── input.c       line editor, highlighting, completion, history
│   ├── complete.c    completion sources, "did you mean"
│   ├── prompt.c      prompt templates and themes
│   ├── builtins.c    builtins and `tsh`
│   ├── color.c       color specs
│   ├── plugin.c      plugin loader
│   └── util.c        strings and helpers
├── tests/run.sh      regression tests
├── examples/         sample rc file and plugin
└── builds/           prebuilt binaries
```
