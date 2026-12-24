# Isoline for VS Code

Gives VS Code the debugger type `isoline`, which starts `isoline debug`. It is not published. To install it from the
root of the repository:

```sh
ln -s "$PWD/editors/vscode" ~/.vscode/extensions/isoline-debug
```

Then restart VS Code. The setting `isoline.path` names the program where it is not on the `PATH`.
[`docs/debugging.md`](../../docs/debugging.md) says the rest.
