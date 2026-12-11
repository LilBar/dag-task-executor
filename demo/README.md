# Demo: web interface

The page shows real runs of our C++ library. It needs Python 3, and nothing from the internet.

From the root of the repository, in Ubuntu or WSL:

```bash
cmake --preset release
cmake --build --preset release -j
python3 demo/server.py
```

Then open <http://localhost:8080>. From WSL, the browser of Windows works. Stop with Ctrl+C.
If port 8080 is busy: `python3 demo/server.py 8081`.

The terminal version still works: `./build/release/examples/demo_pipeline 4`

## How it works

```text
browser (demo/web)  --- GET /api/run?scenario=log&workers=4&fail=0 --->  demo/server.py
                                                                              |
                                              demo_pipeline --json log 4 0    v
browser draws it    <------------------- JSON --------------------  C++ program, our library
```

| File | Role |
|------|------|
| `examples/demo_pipeline.cpp` | Runs the graph with our library and prints the run as JSON |
| `demo/server.py` | Sends the page, checks the parameters, starts the C++ program |
| `demo/web/app.js` | Asks for a run, draws it, and replays its event log |

## Measuring

- Every time shown is the median of 7 runs. Sequential, 1 worker and N workers take turns.
- Plug in the laptop and close other programs: on battery, times vary by 25% or more.
- The speedup and its limit are both relative to the sequential time. The limit is an estimate:
  its critical path is measured in a run with 1 worker.
- If the executor had to drop an event, the page says that the log is incomplete and shows no
  replay, timeline or critical path.
