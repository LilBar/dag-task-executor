# Contributing

How the team works together on this repository. For installing the tools and
building the project, see [SETUP.md](SETUP.md).

## Rules

1. **Never work directly on `main`.** `main` must always build and pass the
   tests.
2. One branch **per task**, short and focused.
3. **Pull the latest `main`** before starting.
4. Make **small commits** with a clear message.
5. **Push the branch** and open a **Pull Request** targeting `main`.
6. **At least one other member reviews** the PR before merging, and the CI
   must be green.
7. **Do not change shared interfaces** (public headers in `include/`,
   `CMakeLists.txt`, `CMakePresets.json`) without team agreement.

## Branch naming convention

| Prefix      | Use                            | Examples                                   |
|-------------|--------------------------------|--------------------------------------------|
| `feat/`     | new feature                    | `feat/graph`, `feat/executor`, `feat/cancellation` |
| `fix/`      | bug fix                        | `fix/deadlock-on-shutdown`                 |
| `test/`     | adding or fixing tests         | `test/unit-tests`                          |
| `bench/`    | benchmarks                     | `bench/thread-pool`                        |
| `docs/`     | documentation                  | `docs/setup-guide`                         |
| `chore/`    | build, CI, configuration       | `chore/ci-tsan`                            |

Lowercase names, words separated by hyphens.

## Work cycle, step by step

```bash
# 1. Start from the latest main
git switch main
git pull origin main

# 2. Create the task branch
git switch -c feat/graph

# 3. Work, build, test
cmake --build --preset debug -j && ctest --preset debug
cmake --build --preset tsan -j  && ctest --preset tsan

# 4. Commit in small steps
git status
git add include/dag/graph.hpp src/graph.cpp
git commit -m "Add cycle detection to graph"

# 5. Push the branch
git push -u origin feat/graph

# 6. Open a Pull Request targeting main on GitHub and ask for a review
```

If `main` moved forward while you were working:

```bash
git switch main
git pull origin main
git switch feat/graph
git merge main          # resolve any conflicts, then rebuild
git push
```

After the PR is merged:

```bash
git switch main
git pull origin main
git branch -d feat/graph
```

## Before opening a Pull Request

- [ ] the `debug` and `tsan` presets build without warnings
- [ ] `ctest --preset debug` and `ctest --preset tsan` pass
- [ ] the files you changed are formatted with `clang-format`
- [ ] the PR description explains what changed and why
- [ ] shared interfaces were only changed after team agreement

## Commit messages

- One short line (≤ 72 characters) in the imperative mood: `Add task queue`,
  `Fix race in worker shutdown`.
- One commit = one logical change. Avoid "fix", "wip", "update".

## Continuous integration

On every push to `main` and every Pull Request targeting `main`, GitHub
Actions (`.github/workflows/build.yml`) configures and builds the `debug`,
`tsan` and `release` presets on Ubuntu, then runs `ctest`. A PR with a red CI
must not be merged.
