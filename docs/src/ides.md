# CLion and VS Code {#ides}

cx doesn't need an IDE plugin, though VS Code has [one](#the-cx-extension). After every configure it links
`compile_commands.json` into the project root (see
[Editors](dev-tools.md#editors)), and that one file gives an IDE the flags,
include paths and dependencies of every source file. Building, running and
testing stay `cx build`, `cx run` and `cx test`; the IDE only has to call
them.

Without the extension, the steps are the same for both IDEs:

1. **Build once,** so that `compile_commands.json` exists, dependencies are
   fetched and generated headers are written:

   ```console
   $ cx build          # or `cx check`, which is faster
   ```

2. **Open the project folder** (the one with `cx.toml`) in the IDE, which
   reads `compile_commands.json` from there.
3. **Tell the IDE to build with cx**, and to run or debug the programs in
   `target/<profile>/`.

## Where things are

| What | Path |
| --- | --- |
| compile database | `compile_commands.json` (a link to the build tree's, `target/<profile>/cx-ninja/compile_commands.json`, or `target/<profile>/build/...` with the CMake backend; a copy on Windows) |
| the package's binaries | `target/debug/<name>` (`target/release/` with `--release`, `target/<profile>/` for others) |
| examples, benchmarks | `target/debug/examples/<name>`, `target/debug/benches/<name>` |
| test programs | `target/debug/cx-ninja/cx_test_<stem>` (CMake backend: `target/debug/build/`; one per file or directory in `tests/`). In a workspace with several members: `cx_test_<member>_<stem>` |
| dependencies' sources | cx's cache (`~/.cache/cx`, or `CX_HOME`); path dependencies stay where they are |

Tools don't need to work these out: `cx build --all-targets --message-format
json` prints an [`artifact`](output.md) message with the path of each.

With `--target <triple>`, every `target/<profile>/` above is
`target/<triple>/<profile>/`.

## Keeping the IDE current

`compile_commands.json` changes when the build does:

- **After `cx add` or `cx remove`:** they change `cx.toml` and `cx.lock`
  but don't configure. Run `cx build` (or `cx check`), and the new
  dependency's include paths are in the file.
- **After switching profiles:** `cx build --release` points the link at the
  release build tree. The IDE then shows the release flags and defines.
- **New source files:** they're in the file after the next build.

clangd and VS Code's C/C++ extension notice the change by themselves. CLion
has to reload (see below).

## CLion

CLion opens cx projects as a **compilation database project**.

### Opening the project

Choose **File → Open**, select `compile_commands.json` in the project root,
and pick **Open as Project**. Opening the folder works too: CLion offers the
compilation database when the folder has no `CMakeLists.txt`, which a cx
package doesn't.

- **Reloading:** use **Tools → Compilation Database → Reload Compilation
  Database Project** after a change, or turn on automatic reloading under
  **Settings → Build, Execution, Deployment → Compilation Database**.
- **Dependencies:** their headers resolve, navigation and completion work, and
  CLion indexes them as library code. Their sources live in cx's cache,
  outside the project folder, so the Project view doesn't list them. To
  browse them in the Project view, choose a common parent with **Tools →
  Compilation Database → Change Project Root**, or put them into the project
  with [`cx vendor`](vendoring.md), which changes where cx reads them from as
  well.
- **The generated CMake project:** prefer the compilation database to
  opening `target/cx/CMakeLists.txt` (`cx generate`) as a CMake project.
  CLion would configure that project itself, in its own build directory,
  without the cache variables cx passes for profiles and toolchains.

### Building

A compilation database project has no build command of its own. Add one as a
custom build target:

1. **Settings → Tools → External Tools:** add two tools.

   | Name | Program | Arguments | Working directory |
   | --- | --- | --- | --- |
   | `cx build` | `cx` | `build` | `$ProjectFileDir$` |
   | `cx clean` | `cx` | `clean` | `$ProjectFileDir$` |

   Use the full path of `cx` if CLion doesn't find it in its `PATH` (for
   example `~/.local/bin/cx`).
2. **Settings → Build, Execution, Deployment → Custom Build Targets:** add a
   target `cx` with **Build** `cx build` and **Clean** `cx clean`.

**Build → Build Project** now runs `cx build`. Make a second target with
`build --release` for release builds, or with `build --all-targets` to also
build tests and examples.

### Running and debugging

Add a **Custom Build Application** run configuration (**Run → Edit
Configurations → + → Custom Build Application**):

- **Target:** the `cx` build target from above, so it builds first.
- **Executable:** `target/debug/<name>` in the project folder.
- **Program arguments, working directory, environment:** as for any program.

Run and Debug both work: the `debug` profile builds with debug info. To
debug a test, use a target that runs `cx build --tests`, and the executable
`target/debug/cx-ninja/cx_test_<stem>` (`target/debug/build/` with the CMake backend).

## VS Code

### The cx extension

[vscode-cortex](https://github.com/AKJ7/vscode-cortex) runs cx from VS Code, so a project needs no
`tasks.json` or `launch.json`:

- **Building:** **Ctrl+Shift+B** builds, and saving a file runs `cx check`. Errors appear in the Problems
  panel, also those of `cx.toml`.
- **Running and debugging:** **F5** builds and debugs a program, with the CodeLLDB or C/C++ extension.
- **Testing:** the Testing view lists the test programs and their [cases](testing.md), with coverage.
- **Selection:** the status bar shows the profile, target, package and features that are built, and changes them.
- **`cx.toml`:** completion, hover, newer versions of dependencies, and what `cx audit` finds.
- **Language servers:** the C/C++ extension gets each file's flags from cx, and clangd is set up when you agree.

It is a preview and not yet on the Visual Studio Marketplace. To try it, build it from a clone (Node 22 or newer)
and install the file:

```console
$ npm install
$ npm run package                          # writes cx.vsix
$ code --install-extension cx.vsix
```

It needs cx 1.5 and VS Code 1.101, or newer. Its README describes the settings. The sections below are for VS Code
without it.

### Language extensions

Pick **one** language extension:

- **clangd** (`llvm-vs-code-extensions.vscode-clangd`): finds
  `compile_commands.json` in the project root by itself; nothing to set.
- **C/C++** (`ms-vscode.cpptools`): point it at the file in
  `.vscode/settings.json`:

  ```json
  {
      "C_Cpp.default.compileCommands": "${workspaceFolder}/compile_commands.json"
  }
  ```

With both installed, turn off one of them. With clangd, that means
`"C_Cpp.intelliSenseEngine": "disabled"` in `.vscode/settings.json`, so that
you don't get two sets of errors. You don't need the CMake Tools extension:
the project root has no `CMakeLists.txt`, and cx runs CMake itself.

Dependencies' headers resolve once they're in `compile_commands.json`. Go to
Definition opens them from cx's cache.

### Building: `.vscode/tasks.json`

```json
{
    "version": "2.0.0",
    "tasks": [
        {
            "label": "cx build",
            "type": "process",
            "command": "cx",
            "args": ["build"],
            "group": { "kind": "build", "isDefault": true },
            "problemMatcher": {
                "base": "$gcc",
                "fileLocation": ["autoDetect", "${workspaceFolder}"]
            }
        },
        {
            "label": "cx test",
            "type": "process",
            "command": "cx",
            "args": ["test"],
            "group": { "kind": "test", "isDefault": true },
            "problemMatcher": {
                "base": "$gcc",
                "fileLocation": ["autoDetect", "${workspaceFolder}"]
            }
        },
        {
            "label": "cx check",
            "type": "process",
            "command": "cx",
            "args": ["check"],
            "problemMatcher": {
                "base": "$gcc",
                "fileLocation": ["autoDetect", "${workspaceFolder}"]
            }
        }
    ]
}
```

**Ctrl+Shift+B** builds. The `$gcc` problem matcher reads GCC's and Clang's
diagnostics, so errors and warnings show up in the Problems panel. On
Windows with MSVC, use `$msCompile` instead.

### Running and debugging: `.vscode/launch.json`

With the C/C++ extension (GDB, or LLDB on macOS through `"MIMode": "lldb"`):

```json
{
    "version": "0.2.0",
    "configurations": [
        {
            "name": "Debug demo",
            "type": "cppdbg",
            "request": "launch",
            "program": "${workspaceFolder}/target/debug/demo",
            "args": [],
            "cwd": "${workspaceFolder}",
            "preLaunchTask": "cx build",
            "MIMode": "gdb"
        }
    ]
}
```

Replace `demo` with the package's name. **F5** builds with `cx build`, then
starts the debugger. With CodeLLDB (`vadimcn.vscode-lldb`), use
`"type": "lldb"` and drop `MIMode`. On Windows with MSVC, use
`"type": "cppvsdbg"` and `target/debug/demo.exe`.

To debug a test, add a task that runs `cx build --tests` and a
configuration whose `program` is `target/debug/cx-ninja/cx_test_<stem>`.

## Opening a workspace

In a [workspace](workspaces.md), open the workspace root. One
`compile_commands.json` there covers every member, and all members' binaries
are in the root's `target/<profile>/`. Use `-p <member>` in the build
commands to build just one.

## When includes don't resolve

- **No `compile_commands.json` in the root:** no build has configured yet, or
  `build.compile-commands` is `"none"` or another directory (see
  [Editors](dev-tools.md#editors)). Visual Studio generators write no
  compile database; cx uses Ninja when it's installed.
- **cx warns about a `compile_commands.json` it didn't make:** cx leaves your
  own file alone. Delete it, or set `build.compile-commands` to another
  directory and point the IDE there.
- **A new dependency's headers are missing:** run `cx build` after `cx add`,
  then reload (CLion).
- **Generated headers are missing** (`[[generate]]` outputs, `<name>/export.h`):
  they exist after a build, not after `cx generate` alone.
- **A `system` dependency's headers are missing:** CMake's `find_package`
  didn't find their include directories, so the build fails the same way.
  Fix that first (see [Dependencies](dependencies.md)).
