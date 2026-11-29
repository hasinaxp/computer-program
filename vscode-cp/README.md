# computer program (.cp) for VS Code

- syntax highlighting (f-string holes, tagged unions, templates, lambdas)
- live diagnostics from the compiler itself: `cpc --check --stdin file.cp`
- outline / breadcrumbs, workspace symbols (Ctrl+T)
- go to definition (functions + overloads, structs, fields, enum members,
  defines, globals, locals, `import "x"`), find references
- hover with the declaration and its `//` comments
- completion: locals, everything visible through imports + std, a module's public names after `module.`, struct fields
  after `.` (and UFCS functions whose first parameter fits), module names
- signature help for calls, UFCS calls and union members
- F5 / ▶: compile and run the current file; "cp: Show IR"

Settings: `cp.compilerPath` (default: `cpc` in the workspace root, next to the
file or upward, else PATH), `cp.extraArgs`, `cp.checkOnType`, `cp.checkDelay`.

Build + install: `cd vscode-cp && npx @vscode/vsce package && code --install-extension cp-language-0.1.0.vsix`
