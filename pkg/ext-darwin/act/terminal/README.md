# macOS terminal

`ExtTerminal`, a product of [`pkg/ext-darwin`](../../README.md), is a program in a pseudo-terminal. Ext's engine
starts it, confines it when it is given a grant, and ends everything that was started in the terminal:

```swift
import ExtTerminal

let terminal = try Terminal(.init(executable: "/bin/zsh", environment: ["HOME=/Users/me"]),
                            size: .init(columns: 120, rows: 40))
terminal.write(Data("ls\r".utf8), timeout: 1)
while terminal.exitCode == nil {
    if let data = terminal.read(timeout: 0.1) { show(data) }
}
```

It has no iOS side: an app there starts no programs.

## The guest

`Guest` is a private Ext package executable, `system.terminal.darwin`, that serves `ext.system.terminal/v1`
([what it does](../../../../tests/fixtures/system/terminal/v1/README.md)).

`scripts/terminal-darwin.sh` builds it and runs the shared cases.
