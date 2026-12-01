# Developer setup guide

Technical guide for the team: installing the tools on each operating system,
building, testing, formatting and troubleshooting.
The Git workflow is described in [CONTRIBUTING.md](CONTRIBUTING.md).

Run the commands in the **Ubuntu (WSL)** terminal on Windows, in **Terminal**
on macOS, or in a regular terminal on Ubuntu.

## Contents

1. [Supported systems and required tools](#1-supported-systems-and-required-tools)
2. [Step-by-step setup](#2-step-by-step-setup)
3. [Building the project](#3-building-the-project)
4. [Running the tests](#4-running-the-tests)
5. [Repository layout and adding files](#5-repository-layout-and-adding-files)
6. [Formatting C++ code](#6-formatting-c-code)
7. [Build configurations explained](#7-build-configurations-explained)
8. [Troubleshooting](#8-troubleshooting)
9. [Everyday commands](#9-everyday-commands)

---

## 1. Supported systems and required tools

| System          | How we work                                       | Compiler                     |
|-----------------|---------------------------------------------------|------------------------------|
| **Windows**     | Ubuntu inside **WSL2** (no native Windows build)  | GCC 11+ (inside WSL)         |
| **Ubuntu**      | Native, Ubuntu **22.04 or newer**                 | GCC 11+                      |
| **macOS**       | Native, with the Xcode Command Line Tools         | Apple Clang (`g++` = Clang)  |

The **reference compiler is GCC on Ubuntu**: it is the one used by the GitHub
Actions CI. On macOS, `g++` is actually Apple Clang; the code must compile with
both, and the CI has the final word before a merge.

| Tool         | Minimum version  | Purpose                               |
|--------------|------------------|---------------------------------------|
| GCC (`g++`)  | 11 (Apple Clang on macOS) | C++17 compiler               |
| CMake        | 3.21             | Build generation, presets             |
| Make         | any              | Generator used by the presets         |
| Git          | 2.30             | Version control                       |
| clang-format | 14               | Code formatting (recommended)         |

No external library is needed: the project only uses the C++17 standard
library (`std::thread`, `std::mutex`, ...) and pthread, which is provided by
the system.

---

## 2. Step-by-step setup

Follow the steps **in order**. In step 1, only do the part for your system.

### Step 0 — Get access to the GitHub repository

1. Create an account on [github.com](https://github.com) if needed.
2. Send your GitHub username to the repository owner.
3. Accept the invitation you receive by e-mail (or on
   [github.com/notifications](https://github.com/notifications)).

### Step 1 — Install the tools

#### 1.A Windows (through WSL2)

On Windows we do **not** build natively: we use Ubuntu inside WSL2.

1. Open **PowerShell as administrator** (right-click the Start menu →
   "Terminal (Admin)") and run:

   ```powershell
   wsl --install -d Ubuntu-22.04
   ```

2. Restart the PC if asked.
3. Open **Ubuntu 22.04** from the Start menu and choose a Linux username and
   password (the password is not displayed while typing: this is normal).
4. In this Ubuntu terminal, install the tools:

   ```bash
   sudo apt update
   sudo apt install -y build-essential cmake git clang-format
   ```

5. Install [VS Code](https://code.visualstudio.com/) or
   [Cursor](https://cursor.com/) **on Windows**, then the **WSL** extension
   (Microsoft). The editor runs on Windows but works inside Ubuntu.

> If you already cloned the repository on Windows (for example in
> `C:\Users\...`), **do not use that copy**: clone it again inside WSL in
> step 4. The `/mnt/c/...` folder is slow and causes line-ending problems.

#### 1.B macOS

1. Install Apple's build tools (Clang, Make, Git):

   ```bash
   xcode-select --install
   ```

2. Install [Homebrew](https://brew.sh) if you don't have it yet:

   ```bash
   /bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)"
   ```

   At the end, Homebrew prints two commands (`echo ... >> ~/.zprofile` and
   `eval ...`): **copy and run them** (required on Apple Silicon M1/M2/M3 Macs).

3. Install CMake and clang-format:

   ```bash
   brew install cmake clang-format
   ```

4. Install [VS Code](https://code.visualstudio.com/) or
   [Cursor](https://cursor.com/).

#### 1.C Ubuntu (native)

Ubuntu **22.04 or newer** is required (Ubuntu 20.04 ships a GCC and a CMake
that are too old).

```bash
sudo apt update
sudo apt install -y build-essential cmake git clang-format
```

Then install [VS Code](https://code.visualstudio.com/) or
[Cursor](https://cursor.com/).

#### Check the versions (all systems)

```bash
g++ --version          # Ubuntu/WSL: 11.x or newer; macOS: prints "Apple clang"
cmake --version        # 3.21 or newer
git --version
clang-format --version
```

If a version is too old, see [Troubleshooting](#8-troubleshooting).

### Step 2 — Configure Git (once per machine)

Use **the same e-mail address as your GitHub account**:

```bash
git config --global user.name  "First Last"
git config --global user.email "you@example.com"
git config --global core.autocrlf input
git config --global pull.rebase false
git config --global init.defaultBranch main
```

`core.autocrlf input` guarantees that you never commit Windows line endings
(the repository uses LF everywhere, see `.gitattributes`).

### Step 3 — Connect to GitHub with an SSH key

GitHub no longer accepts passwords for `git push`. The simplest solution is an
SSH key (same procedure on WSL, macOS and Ubuntu):

```bash
ssh-keygen -t ed25519 -C "you@example.com"   # press Enter 3 times
cat ~/.ssh/id_ed25519.pub                    # copy the printed line
```

1. On GitHub: profile picture → **Settings** → **SSH and GPG keys** →
   **New SSH key**, paste the line, save.
2. Test it:

   ```bash
   ssh -T git@github.com
   ```

   Answer `yes` to the first question. The message
   `Hi <your-name>! You've successfully authenticated` means it works.

> On Windows, do this step **in the Ubuntu terminal**: the key must exist
> inside WSL, not only on Windows.

### Step 4 — Clone the repository

```bash
mkdir -p ~/projects
cd ~/projects
git clone git@github.com:LilBar/dag-task-executor.git
cd dag-task-executor
```

On Windows, the repository is now in the Linux file system
(`~/projects/dag-task-executor`), which is what we want.

### Step 5 — Open the project in your editor

From the repository folder:

```bash
code .        # VS Code
cursor .      # or Cursor
```

On Windows, check that the bottom-left corner of the editor shows
**WSL: Ubuntu**; otherwise install the WSL extension and try again.

Recommended editor extensions:

- **EditorConfig for VS Code**: applies `.editorconfig` (LF, UTF-8, 4 spaces);
- **CMake Tools**: detects our presets automatically;
- **C/C++** (Microsoft) or **clangd**: completion and code navigation.

You can also enable "Format On Save" so that `.clang-format` is applied every
time you save.

### Step 6 — First build and tests

```bash
cmake --preset debug   && cmake --build --preset debug -j   && ctest --preset debug
cmake --preset tsan    && cmake --build --preset tsan -j    && ctest --preset tsan
cmake --preset release && cmake --build --preset release -j && ctest --preset release
```

As long as no test exists, `ctest` prints `No tests were found`: this is
normal. Build output goes to `build/<preset>/`, which is ignored by Git.

### Step 7 — Check the formatter

```bash
clang-format --dump-config > /dev/null && echo "clang-format OK"
```

### Step 8 — Create your first branch

We **never work directly on `main`**:

```bash
git switch main
git pull origin main
git switch -c feat/my-task
```

The rest (commits, push, Pull Request, review) is described in
[CONTRIBUTING.md](CONTRIBUTING.md).

### Final checklist

- [ ] `g++ --version` and `cmake --version` show the right versions
- [ ] `ssh -T git@github.com` greets you by name
- [ ] the repository is in `~/projects/dag-task-executor` (on Windows: inside WSL)
- [ ] `cmake --preset debug && cmake --build --preset debug` succeeds
- [ ] the editor is open on the repository (on Windows: in WSL mode)
- [ ] you are on a work branch, not on `main`

---

## 3. Building the project

The project uses **CMake presets** (`CMakePresets.json`): everyone builds
with exactly the same options. Each preset has its own build directory in
`build/<preset>/`. All commands are run from the repository root.

```bash
# Debug (daily development)
cmake --preset debug
cmake --build --preset debug -j

# TSan (data race detection)
cmake --preset tsan
cmake --build --preset tsan -j

# Release (performance, benchmarks)
cmake --preset release
cmake --build --preset release -j
```

The executables are then located in:

```text
build/<preset>/tests/        -> tests
build/<preset>/benchmarks/   -> benchmarks
build/<preset>/examples/     -> demos
```

List the available presets with `cmake --list-presets`.

---

## 4. Running the tests

```bash
ctest --preset debug
ctest --preset tsan
ctest --preset release
```

To run a single test and see all of its output:

```bash
ctest --preset debug -R test_graph -V
# or directly:
./build/debug/tests/test_graph
```

> As long as no `tests/test_*.cpp` file exists, `ctest` prints
> "No tests were found": this is normal.

---

## 5. Repository layout and adding files

```text
dag-task-executor/
├── CMakeLists.txt         # main configuration
├── CMakePresets.json      # shared presets: debug / tsan / release
├── include/               # public headers (.hpp) of the library
├── src/                   # implementation (.cpp) of the library
├── tests/                 # tests: one test_*.cpp file = one executable
├── benchmarks/            # benchmarks: one bench_*.cpp file = one executable
├── examples/              # demos: one *.cpp file = one demo_* executable
└── .github/workflows/     # continuous integration (GitHub Actions)
```

Rules to know:

- **`dag_executor` library**: every `.cpp` in `src/` (including
  subdirectories) is compiled **exactly once** into this library.
  Tests, benchmarks and demos only link against it.
  As long as `src/` contains no `.cpp` file, the library is header-only.
- Headers in `include/` are included with quotes, for example
  `#include "dag/graph.hpp"` for the file `include/dag/graph.hpp`.
- **Tests**: each `tests/test_<name>.cpp` has its own `main()` and becomes the
  `test_<name>` executable. A test passes if `main()` returns `0`.
  No test framework is used for now.
- **Benchmarks**: each `benchmarks/bench_<name>.cpp` becomes `bench_<name>`.
  They are not run by `ctest`; run them from the `release` preset.
- **Demos**: each `examples/<name>.cpp` becomes `demo_<name>`.
- After adding a new `.cpp` file, a plain `cmake --build --preset debug` is
  enough: CMake detects the new file.

---

## 6. Formatting C++ code

The style is defined in `.clang-format` (Google-based, 4-space indentation,
100 columns, no tabs, sorted and grouped includes).
`.editorconfig` also configures the editor (UTF-8, LF, 4 spaces, final newline).

Format one file:

```bash
clang-format -i src/graph.cpp
```

Format only the C++ files you changed on your branch (recommended before
every Pull Request):

```bash
git diff --name-only --diff-filter=d origin/main -- '*.cpp' '*.hpp' '*.h' | xargs -r clang-format -i
```

Check without modifying:

```bash
git ls-files '*.cpp' '*.hpp' '*.h' | xargs -r clang-format --dry-run --Werror
```

(`xargs -r` avoids running `clang-format` with no file; if `xargs` on macOS
rejects the option, simply remove `-r`.)

> Do not reformat the whole repository in a Pull Request that does something
> else: it makes the review unreadable and creates conflicts for everyone.

---

## 7. Build configurations explained

| Preset    | Main options                                          | When to use it                           |
|-----------|-------------------------------------------------------|------------------------------------------|
| `debug`   | `-g`, no optimization, `assert` enabled               | Development, debugging (`gdb` / `lldb`)  |
| `tsan`    | `-fsanitize=thread -g -O1 -fno-omit-frame-pointer`    | Before every PR that touches concurrency |
| `release` | `-O3 -DNDEBUG`                                        | Benchmarks, performance measurements     |

Options shared by all presets:

- strict C++17 (`-std=c++17`, no GNU extensions);
- `-Wall -Wextra` warnings;
- pthread linked through `Threads::Threads`;
- GCC 11 minimum (configuration fails with an older GCC); on macOS, `g++`
  is Apple Clang, which is accepted;
- `compile_commands.json` generated in `build/<preset>/` (useful for clangd).

**ThreadSanitizer (TSan)** instruments every memory access to detect
*data races* between threads. Programs run 5 to 15 times slower: this is
normal. A `WARNING: ThreadSanitizer: data race` report is a real bug to fix,
not a false positive to ignore. The `tsan` test preset stops the program at
the first error (`halt_on_error=1`).

Available CMake options (all `ON` by default):
`DAG_BUILD_TESTS`, `DAG_BUILD_BENCHMARKS`, `DAG_BUILD_EXAMPLES`. Example:

```bash
cmake --preset release -DDAG_BUILD_TESTS=OFF
```

For personal settings (another compiler, Ninja, ...), create a
`CMakeUserPresets.json` file: it is ignored by Git. Do not change
`CMakePresets.json` without team agreement.

---

## 8. Troubleshooting

**`CMake 3.21 or higher is required` / `Unrecognized "version" field`**
Your CMake is too old. On Ubuntu 22.04, `sudo apt install cmake` is enough.
On older versions, install CMake from
[the Kitware APT repository](https://apt.kitware.com/) or with
`pip install --user cmake`.

**`Could not read presets from ...` / `No such preset`**
Run the commands from the repository root (where `CMakePresets.json` is).
Check with `cmake --list-presets`.

**`No CMAKE_CXX_COMPILER could be found` / `g++: not found`**
Install the compiler: `sudo apt install -y build-essential`.

**`GCC 11 or newer is required`**
Install a newer version (`sudo apt install g++-12`), then create a personal
`CMakeUserPresets.json` that sets `CMAKE_CXX_COMPILER` to `g++-12`.

**The build behaves strangely after a configuration change**
Delete the build directory of that preset and configure again:

```bash
rm -rf build/debug
cmake --preset debug
```

**`FATAL: ThreadSanitizer: unexpected memory mapping`**
Some recent Linux kernels use more address randomization than TSan supports.
Fix it temporarily (until the next reboot):

```bash
sudo sysctl vm.mmap_rnd_bits=28
```

**The build is very slow / Git shows every file as modified**
The repository is probably cloned in `/mnt/c/...`. Clone it again in `~/`
(see [step 4](#step-4--clone-the-repository)). Also check
`git config --global core.autocrlf input`.

**`$'\r': command not found` when running a script**
The file has Windows line endings (CRLF). `.gitattributes` forces LF for new
checkouts; to repair an existing copy: `git add --renormalize . && git status`.

**WSL does not start / no network**
In PowerShell: `wsl --shutdown`, then reopen Ubuntu. Update WSL with
`wsl --update`.

**`Permission denied (publickey)` on `git clone` / `git push`**
Your SSH key is not registered on GitHub, or it was created in another
environment (for example on Windows instead of WSL). Redo
[step 3](#step-3--connect-to-github-with-an-ssh-key) in the terminal you work
in, then test with `ssh -T git@github.com`.

**macOS: `xcrun: error: invalid active developer path`**
The Command Line Tools are missing (often after a macOS update):
`xcode-select --install`.

**macOS: `cmake: command not found` after `brew install`**
Homebrew is not in your `PATH` (Apple Silicon Macs). Run
`echo 'eval "$(/opt/homebrew/bin/brew shellenv)"' >> ~/.zprofile`, then
open a new terminal.

**macOS: code compiles on my machine but fails in CI (or the other way round)**
On macOS, `g++` is Apple Clang and the standard library is libc++, while the
CI uses GCC and libstdc++. A missing `#include` (for example `<algorithm>`,
`<functional>`, `<cstdint>`) often works on one and fails on the other: add
the missing header. The CI (Ubuntu + GCC) has the final word.

---

## 9. Everyday commands

| Action                              | Command                                                    |
|-------------------------------------|------------------------------------------------------------|
| Update `main`                       | `git switch main && git pull origin main`                  |
| Build (debug)                       | `cmake --build --preset debug -j`                          |
| Run the tests                       | `ctest --preset debug`                                     |
| Look for data races                 | `cmake --build --preset tsan -j && ctest --preset tsan`    |
| Optimized build (benchmarks)        | `cmake --build --preset release -j`                        |
| Format a file                       | `clang-format -i src/file.cpp`                             |
| Start again from a clean build      | `rm -rf build/debug && cmake --preset debug`               |

If `cmake --build` says the preset is not configured, run
`cmake --preset <name>` first.
