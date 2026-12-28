# The ctx project file

A folder's selections for ctx live in its project file, `ctx.toml` unless you name
another. It is your own: `ctx set` keeps it out of git through the repository's
`.git/info/exclude`, and the tracked `.gitignore` is left alone. Each developer
chooses their own selections, and their own file name.

```toml
docker = "orbstack"
profile = "work"

[env]
DEVELOPER_DIR = "/Applications/Xcode.app/Contents/Developer"
```

- **Top level:** selections (`docker`, `browser`, `prefer_<kind>`, ...) and the
  `profile` to use. `ctx set`, `ctx clear`, `ctx default` and `ctx profile use` edit
  only this part.
- **`[env]`:** variables that `ctx run`, `ctx shell` and every adapter ctx runs get in
  this folder and below. A profile's `[profiles."<name>".env]` in `config.toml` adds
  the ones the file does not set. Neither replaces a variable already set in the
  caller's environment.

Values are double-quoted strings. Sections other than `[env]` are ignored.

## Which file ctx reads

ctx looks for the name in the working directory and each folder above it, up to your
home directory. For a selection, the nearest file that sets it wins, then a
`[projects."<path>"]` entry or the profile it names, then the `<key>_default` in your
`config.toml`. For `[env]`, the nearest file wins for each variable.

The name is, in order:

1. `CTX_FILE`, for one shell or job (`CTX_FILE=context.toml ctx status`);
2. `file = "context.toml"` at the top level of your `config.toml`;
3. `ctx.toml`.

It is a plain file name, never a path. It cannot be set inside the project file,
since ctx must know the name to find the file.

Your `config.toml` is ctx's user-wide configuration: `$EXT_HOME/config.toml`, by
default `~/.config/ext/config.toml` (`%APPDATA%\ext\config.toml` on Windows).

## Which folder is the project

ctx records the folder you work in, and the project it belongs to, in the system
graph. The project is the nearest folder, from the working directory up, that holds
your project file or one of the names in `project_markers` at the top level of your
`config.toml`:

```toml
project_markers = ".git,Cargo.toml,.hg"
```

Without `project_markers` the names are `.git`, `go.mod` and `package.json`; an empty
`project_markers = ""` leaves only the project file. Without any of them, the project is
the folder itself. ctx decides this and the ledger records the folder it is given.

## Writing another file for one command

`--file <name>` makes one command write another file in the current folder:

```sh
ctx set --file context.toml docker orbstack
ctx clear --file context.toml docker
ctx profile use --file context.toml work
ctx default php composer --file context.toml
ctx computer hooks install claude --file context.toml
```

For `ctx set` and `ctx clear` it comes first, since what follows a selection is the
adapter's own options. It does not change which file ctx reads: when it names a file
other than the one ctx looks for, ctx says so, and `CTX_FILE` or `file =` makes it
the one read.

`ctx clear` with no selector removes every selection and keeps `[env]`; the file goes
once nothing is left in it.

Earlier versions used a `.ctx` file in the same format. ctx no longer reads it: rename
it to `ctx.toml` (or set `file = ".ctx"` to keep the old name).
