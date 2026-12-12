# svlens for VS Code

The extension runs the `svlens` CLI on your design and shows its JSON report
findings as editor diagnostics. It has no npm runtime dependencies. It is not
published to the Marketplace; publishing needs a publisher account, which is
not configured here.

## Run the extension

The extension does not include svlens. Build or install `svlens` first (see
`docs/install.md`).

Start a VS Code window with the extension loaded from this directory, and
open your RTL project in that window:

```bash
code --extensionDevelopmentPath=/path/to/svlens/vscode /path/to/rtl-project
```

To debug the extension itself, open the `vscode/` directory in VS Code and
press F5. Choose **VS Code Extension Development** if VS Code asks for a
debugger. An Extension Development Host window opens; open your RTL project
in it.

## Settings

| Setting | Meaning |
|---|---|
| `svlens.binary` | The svlens executable. An absolute path; a path relative to the workspace folder (any value with a path separator, e.g. `build/svlens`); or a command name looked up on `PATH` (default `svlens`). |
| `svlens.top` | Elaboration top module. You are prompted when it is empty. |
| `svlens.filelist` | Filelist path relative to the workspace folder, passed as `-F`. Paths inside the filelist resolve relative to the filelist's own directory, not the workspace folder. |
| `svlens.extraArgs` | Extra svlens arguments for every run, one array element per argument, e.g. `["-I", "rtl/include", "-D", "SYNTH"]`. |
| `svlens.connArgs` | Extra arguments for connectivity runs only, e.g. `["--waiver", "conn_waivers.yaml", "--check-protocol"]`. |
| `svlens.cdcArgs` | Extra arguments for CDC runs only, e.g. `["--sdc", "syn/clocks.sdc", "--waiver", "cdc_waivers.yaml"]`. |

svlens runs in the workspace folder, so relative paths in the argument
settings resolve there. The extension always sets `--top`, `--format json`,
and `-o` itself; the argument settings must not contain `--top`, `--format`,
`-o`, or `--output`. To get the same CDC results as your command-line flow,
give the extension the same SDC, waiver, and clock options in
`svlens.cdcArgs`. Without them it can report crossings that your CLI run does
not.

With `svlens.filelist` empty, the extension analyzes only the active file, and
only if it is a SystemVerilog or Verilog file (`.sv`, `.svh`, `.v`, `.vh`).
A design whose modules are spread over several files needs
`svlens.filelist`. svlens reads the saved file on disk; unsaved editor changes
are not analyzed. In a multi-root workspace, the folder containing the active
file is used, or the first folder when no file is open.

## Commands

**svlens: Run Connectivity** shows source-backed issues as editor
diagnostics. **svlens: Run CDC** shows source-backed crossing diagnostics,
writes a crossing summary to the svlens Output channel, and fills the
**svlens CDC Crossings** Explorer view. The view groups every crossing by
category (VIOLATION, CAUTION, CONVENTION, INFO, WAIVED), including crossings
without a source location. Selecting a located crossing opens its destination
FF, or its source when only that is known.

The svlens Output channel shows what was analyzed, svlens's warnings, and a
count of findings without a source location. Findings without a file and line
are not given an invented editor position. Findings in files outside the
workspace folder, such as shared IP, are still shown in the Problems panel and
counted separately.

If svlens fails (exit code 255: bad option, unreadable input, or a
compilation error), the extension shows the first error line and clears the
previous results of that command. Compiler diagnostics of the form
`file:line:column: error: message` appear in the Problems panel, and the full
svlens output is in the svlens Output channel. A missing executable is
reported as "svlens executable not found" with a pointer to `svlens.binary`.
