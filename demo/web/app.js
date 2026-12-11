// DAG Task Executor: the web interface.
//
// HOW THE PAGE GETS ITS DATA
//
//   1. The user presses Run               -> runScenario()
//   2. The page asks the Python server    -> callBackend():  GET /api/run?scenario=log&workers=4&fail=0
//   3. The server runs our C++ program    -> demo_pipeline --json log 4 0
//   4. The C++ program really executes the graph, and prints what happened as JSON
//   5. The server sends that JSON back, and the page draws it    -> showRun()
//
// The page never computes a time or a result itself. The replay is also real: the JSON holds
// the executor's event log, and stateAt(node, t) reads the state of a task at time t from it.
//
// CONTENTS: 1 helpers, 2 backend, 3 run, 4 graph, 5 timeline, 6 replay, 7 results,
//           8 task panel, 9 compare, 10 event log, 11 how it works, 12 start
'use strict';

// ---------------------------------------------------------------------------
// 1. Helpers
// ---------------------------------------------------------------------------

const byId = (id) => document.getElementById(id);

// Creates an HTML element: html('p', {class: 'note'}, 'some text', anotherElement).
// Text is always added as text, never as HTML, so task names cannot inject markup.
function html(tag, attributes = {}, ...children) {
  return fill(document.createElement(tag), attributes, children);
}

// The same for an SVG element.
function svg(tag, attributes = {}, ...children) {
  return fill(document.createElementNS('http://www.w3.org/2000/svg', tag), attributes, children);
}

function fill(element, attributes, children) {
  for (const [name, value] of Object.entries(attributes)) {
    if (name.startsWith('on')) element.addEventListener(name.slice(2), value);
    else element.setAttribute(name, value);
  }
  element.append(...children);
  return element;
}

// A value that the event log does not hold is null or undefined.
const formatMs = (ms) => (ms == null ? 'unavailable' : `${ms.toFixed(ms < 1 ? 2 : 1)} ms`);
const formatTimes = (x) => (x == null ? 'unavailable' : `${x.toFixed(2)}×`);

const SCENARIO_NAMES = {
  log: 'Log analysis pipeline', chain: 'Chain', fanout: 'Wide fan-out',
  diamond: 'Diamond', cycle: 'Graph with a cycle',
};
const ICONS = { pending: '○', ready: '◔', running: '▶', succeeded: '✓', failed: '✗', skipped: '–' };

// Everything the page knows.
const app = {
  run: null,          // The JSON of the last run, exactly as the backend sent it.
  history: [],        // history[node]: the events of that task.
  dependents: [],     // dependents[node]: the tasks that wait for it.
  endTime: 0,         // Time of the last event, in ms.
  canReplay: false,   // False if the graph was rejected, or if its event log is incomplete.
  time: 0,            // Where the replay is now, in ms.
  playing: false,
  selected: null,     // The task shown in the side panel.
  busy: false,        // True while waiting for the backend.
};

// ---------------------------------------------------------------------------
// 2. Backend
// ---------------------------------------------------------------------------

// Asks the server for one real run. Returns the JSON, or throws an Error with a clear message.
async function callBackend(scenario, workers, fail) {
  const parameters = new URLSearchParams({ scenario, workers, fail: fail ? '1' : '0' });
  let response;
  try {
    response = await fetch(`/api/run?${parameters}`);
  } catch {
    throw new Error('Cannot reach the server. Start it with: python3 demo/server.py');
  }
  let data;
  try {
    data = await response.json();
  } catch {
    throw new Error(`The server sent an unreadable answer (HTTP ${response.status}).`);
  }
  if (!response.ok) throw new Error(data.error || `The server answered HTTP ${response.status}.`);
  return data;
}

function showError(message) {
  byId('error-text').textContent = message;
  byId('error').hidden = false;
}

// While the backend works, the controls are locked and the given button shows a spinner.
function setBusy(busy, button) {
  app.busy = busy;
  document.body.classList.toggle('busy', busy);
  button.classList.toggle('loading', busy);
  updateControls();
}

// ---------------------------------------------------------------------------
// 3. Run
// ---------------------------------------------------------------------------

function chosenSettings() {
  const scenario = byId('scenario').value;
  return {
    scenario,
    workers: document.querySelector('input[name=workers]:checked').value,
    fail: byId('fail').checked && scenario !== 'cycle',
  };
}

function updateControls() {
  const isCycle = byId('scenario').value === 'cycle';
  for (const control of document.querySelectorAll('#controls input, #controls select, #run')) {
    control.disabled = app.busy;
  }
  byId('fail').disabled = app.busy || isCycle;
  for (const radio of document.querySelectorAll('input[name=workers]')) {
    radio.disabled = app.busy || isCycle;
  }
  byId('compare-run').disabled = app.busy || isCycle;
  byId('run-text').textContent = byId('run').classList.contains('loading') ? 'Running…' : 'Run';
}

async function runScenario(event) {
  event.preventDefault();
  if (app.busy) return;
  const { scenario, workers, fail } = chosenSettings();
  pause();
  byId('error').hidden = true;
  setBusy(true, byId('run'));
  byId('graph-hint').textContent = 'The C++ program is running…';
  byId('graph-hint').hidden = false;
  try {
    showRun(await callBackend(scenario, workers, fail));
    byId('run').classList.remove('changed');
  } catch (error) {
    showError(error.message);
  }
  byId('graph-hint').textContent = 'Choose a scenario and press Run.';
  byId('graph-hint').hidden = app.run !== null;
  setBusy(false, byId('run'));
}

// Draws a new run everywhere.
function showRun(run) {
  app.run = run;
  app.selected = null;
  app.time = 0;

  app.dependents = run.nodes.map(() => []);
  for (const [from, to] of run.edges) app.dependents[from].push(to);

  // A rejected graph (cycle) has no events.
  const events = run.events || [];
  app.history = run.nodes.map(() => []);
  for (const event of events) app.history[event.node].push(event);
  app.canReplay = run.validation.ok && run.trace_complete && run.nodes.every(hasFullHistory);
  app.endTime = events.length ? events[events.length - 1].t_ms : 0;

  const settings = run.validation.ok
    ? `, ${run.workers} worker${run.workers > 1 ? 's' : ''}` + (run.fail ? ', with a failing task' : '')
    : '';
  byId('graph-title').textContent = SCENARIO_NAMES[run.scenario] + settings;
  byId('cycle-banner').hidden = run.validation.ok;
  byId('cycle-text').textContent = run.validation.error || '';
  byId('slider').max = app.endTime || 1;
  byId('slider').disabled = byId('play').disabled = !app.canReplay;

  drawGraph();
  drawTimeline();
  drawLog();
  drawResults();
  drawTask();
  openTab('side', 'results');
  if (app.canReplay) play();
  else updateReplay();
}

// Are all the events of this task in the log? The C++ program checks it too.
function hasFullHistory(task) {
  const expected = didRun(task) ? `ready,running,${task.state}` : task.state;
  return app.history[task.id].map((event) => event.state).join() === expected;
}

const didRun = (task) => task.state === 'succeeded' || task.state === 'failed';

// ---------------------------------------------------------------------------
// 4. Graph
// ---------------------------------------------------------------------------

const NODE_WIDTH = 160, NODE_HEIGHT = 38, COLUMN = 228, ROW = 48;

// Finds the edges that close a cycle, with a depth-first search. They are left out when the
// layers are computed. A valid graph has none.
function findBackEdges(nodes, dependents) {
  const back = new Set();
  const status = nodes.map(() => 'new');
  const visit = (node) => {
    status[node] = 'open';
    for (const next of dependents[node]) {
      if (status[next] === 'open') back.add(`${node}-${next}`);
      else if (status[next] === 'new') visit(next);
    }
    status[node] = 'done';
  };
  // Tasks without dependencies first, so that the picture starts with them.
  const order = [...nodes].sort((a, b) => (a.deps.length > 0) - (b.deps.length > 0));
  for (const node of order) if (status[node.id] === 'new') visit(node.id);
  return back;
}

// Gives every task a position {x, y}, in pixels, as the centre of its box.
function layOut(nodes, back) {
  const parents = nodes.map((n) => n.deps.filter((parent) => !back.has(`${parent}-${n.id}`)));

  // The layer of a task is one more than the highest layer of its parents.
  const layerOf = [];
  const findLayer = (node) =>
    (layerOf[node] ??= 1 + Math.max(-1, ...parents[node].map(findLayer)));
  nodes.forEach((n) => findLayer(n.id));
  const layers = [];
  for (const n of nodes) (layers[layerOf[n.id]] ??= []).push(n.id);

  const position = [];

  // A long chain would be tiny on one line: write it like a snake, five tasks per line.
  if (layers.length > 7 && layers.every((layer) => layer.length === 1)) {
    layers.forEach(([node], i) => {
      const line = Math.floor(i / 5);
      const column = line % 2 === 0 ? i % 5 : 4 - (i % 5);
      position[node] = { x: column * COLUMN, y: line * ROW * 2.2 };
    });
    return position;
  }

  let column = 0;
  for (const layer of layers) {
    // Each task wants to be at the average height of its parents.
    const wanted = new Map(layer.map((node) => {
      const heights = parents[node].map((parent) => position[parent].y);
      return [node, heights.length ? heights.reduce((a, b) => a + b) / heights.length : 0];
    }));
    layer.sort((a, b) => wanted.get(a) - wanted.get(b) || a - b);

    // Then push them apart. A very tall layer is split into columns, shifted by a fraction of a
    // row so that arrows can pass between the boxes.
    const columns = layer.length > 9 ? 2 : 1;
    let y = -Infinity, shift = 0;
    layer.forEach((node, i) => {
      y = Math.max(wanted.get(node), y + ROW / columns);
      shift += (wanted.get(node) - y) / layer.length;
      position[node] = { x: (column + (i % columns)) * COLUMN, y };
    });
    for (const node of layer) position[node].y += shift;
    column += columns;
  }
  return position;
}

// The curve from one box to another.
function edgePath(from, to, isBack, bendEarly) {
  const half = NODE_WIDTH / 2, top = NODE_HEIGHT / 2;
  if (isBack) {
    const high = Math.min(from.y, to.y) - 85;
    return `M${from.x} ${from.y - top} C${from.x} ${high} ${to.x} ${high} ${to.x} ${to.y - top - 3}`;
  }
  if (Math.abs(from.x - to.x) < 1) {  // Straight down, at the turn of the snake.
    return `M${from.x} ${from.y + top} L${to.x} ${to.y - top - 3}`;
  }
  if (to.x < from.x) {  // Right to left, on the second line of the snake.
    return `M${from.x - half} ${from.y} L${to.x + half + 3} ${to.y}`;
  }
  const x1 = from.x + half, x2 = to.x - half - 3, bend = COLUMN - NODE_WIDTH;
  const curve = (a, b) => `C${(a + b) / 2} ${from.y} ${(a + b) / 2} ${to.y} ${b} ${to.y}`;
  // A long arrow is straight where it passes other boxes, and curved at one end.
  return bendEarly
    ? `M${x1} ${from.y} ${curve(x1, Math.min(x1 + bend, x2))} L${x2} ${to.y}`
    : `M${x1} ${from.y} L${Math.max(x2 - bend, x1)} ${from.y} ${curve(Math.max(x2 - bend, x1), x2)}`;
}

function arrowHead(id, color) {
  return svg('marker', { id, viewBox: '0 0 8 8', refX: 7, refY: 4, markerWidth: 9, markerHeight: 9,
    markerUnits: 'userSpaceOnUse', orient: 'auto' }, svg('path', { d: 'M0 0 L8 4 L0 8 Z', fill: color }));
}

function drawGraph() {
  const { nodes, edges, validation } = app.run;
  const back = findBackEdges(nodes, app.dependents);
  const position = layOut(nodes, back);

  // The consecutive pairs of a path are its edges.
  const pairs = (path) => new Set(path.slice(1).map((node, i) => `${path[i]}-${node}`));
  const critical = app.run.critical_path ? app.run.critical_path.nodes : [];
  const criticalEdges = pairs(critical);
  const cycle = validation.cycle.map((name) => nodes.find((n) => n.name === name).id);
  const cycleEdges = pairs(cycle);

  const picture = byId('graph');
  picture.replaceChildren(svg('defs', {},
    arrowHead('arrow', '#46547a'), arrowHead('arrow-linked', '#eaf0fb'),
    arrowHead('arrow-critical', '#ffb831'), arrowHead('arrow-cycle', '#ff6369')));

  // Arrows first, so that the boxes are drawn over them.
  for (const [from, to] of edges) {
    const key = `${from}-${to}`;
    const bendEarly = app.dependents[from].length > 1;
    picture.append(svg('path', {
      d: edgePath(position[from], position[to], back.has(key), bendEarly),
      class: `edge${criticalEdges.has(key) ? ' critical' : ''}${cycleEdges.has(key) ? ' in-cycle' : ''}`,
      'data-from': from, 'data-to': to,
    }));
  }
  for (const { id, name } of nodes) {
    const group = svg('g', {
      'data-node': id, tabindex: 0, role: 'button', 'aria-label': name,
      transform: `translate(${position[id].x - NODE_WIDTH / 2} ${position[id].y - NODE_HEIGHT / 2})`,
      onclick: () => selectTask(id),
      onkeydown: (event) => { if (event.key === 'Enter' || event.key === ' ') { event.preventDefault(); selectTask(id); } },
    },
    svg('rect', { width: NODE_WIDTH, height: NODE_HEIGHT, rx: 8 }),
    svg('text', { x: 12, y: 25, class: 'icon' }),
    svg('text', { x: 36, y: 25 }, name));
    // "base" is kept for ever. The replay adds the state: "node critical running".
    group.dataset.base = `node${critical.includes(id) ? ' critical' : ''}${cycle.includes(id) ? ' in-cycle' : ''}`;
    addHover(group, id);
    picture.append(group);
  }

  // Zoom so that everything fits, but do not enlarge a small graph too much.
  const xs = position.map((p) => p.x), ys = position.map((p) => p.y);
  const left = Math.min(...xs) - NODE_WIDTH / 2, right = Math.max(...xs) + NODE_WIDTH / 2;
  const top = Math.min(...ys) - NODE_HEIGHT / 2 - (back.size ? 70 : 0);
  const bottom = Math.max(...ys) + NODE_HEIGHT / 2;
  const width = Math.max(right - left + 12, 760), height = Math.max(bottom - top + 12, 250);
  picture.setAttribute('viewBox',
    `${(left + right - width) / 2} ${(top + bottom - height) / 2} ${width} ${height}`);
}

// Pointing at a task, in the graph or the timeline, highlights it in both.
function addHover(element, id) {
  element.addEventListener('mouseenter', () => markAll('hover', id));
  element.addEventListener('mousemove', (event) => showTooltip(event, describeTask(id)));
  element.addEventListener('mouseleave', () => { markAll('hover', null); byId('tooltip').hidden = true; });
}

// Gives a class to every picture of one task, and removes it from the other tasks.
function markAll(className, id) {
  for (const element of document.querySelectorAll('[data-node]')) {
    element.classList.toggle(className, Number(element.dataset.node) === id);
  }
}

function describeTask(id) {
  const task = app.run.nodes[id];
  if (!app.run.validation.ok) return `${task.name}\nnever ran: the graph was rejected`;
  if (!didRun(task)) return `${task.name}\n${task.state}, never ran`;
  if (!app.canReplay) return `${task.name}\n${task.state}\ntimes unavailable: incomplete event log` + (task.error ? `\nerror: ${task.error}` : '');
  return `${task.name}\n${task.state}, worker ${task.worker}\nstarted at ${formatMs(task.start_ms)}, took ` +
    formatMs(task.duration_ms) + (task.error ? `\nerror: ${task.error}` : '');
}

function showTooltip(event, text) {
  const box = byId('tooltip');
  box.textContent = text;
  box.hidden = false;
  box.style.left = `${Math.min(event.clientX + 14, innerWidth - box.offsetWidth - 8)}px`;
  box.style.top = `${Math.min(event.clientY + 16, innerHeight - box.offsetHeight - 8)}px`;
}

function selectTask(id) {
  app.selected = id;
  markAll('selected', id);
  for (const edge of document.querySelectorAll('.edge')) {
    edge.classList.toggle('linked', Number(edge.dataset.from) === id || Number(edge.dataset.to) === id);
  }
  drawTask();
  openTab('side', 'task');
}

// ---------------------------------------------------------------------------
// 5. Timeline: one row per worker, one bar per task
// ---------------------------------------------------------------------------

const TIMELINE_LEFT = 82;
let timelineX = () => 0;  // Converts a time into a horizontal position. Set by drawTimeline().

function drawTimeline() {
  const box = byId('timeline');
  if (!app.run) return;
  if (!app.run.validation.ok) {
    box.replaceChildren(html('p', { class: 'empty' },
      'Nothing ran. The graph was rejected before any worker could start a task.'));
    return;
  }
  if (!app.canReplay) {
    box.replaceChildren(html('p', { class: 'empty' },
      'Timeline unavailable: the event log of this run is incomplete.'));
    return;
  }
  const { workers, nodes, critical_path } = app.run;
  // A hidden tab has no width. It is drawn again when it is opened.
  const width = Math.max(box.clientWidth - 34, 300);
  const rowHeight = workers > 4 ? 24 : 38, barHeight = rowHeight - 6;
  const bottom = workers * rowHeight;
  timelineX = (ms) => TIMELINE_LEFT + (ms / app.endTime) * (width - TIMELINE_LEFT - 24);

  const picture = svg('svg', { viewBox: `0 0 ${width} ${bottom + 24}`, height: bottom + 24 });
  for (let i = 0; i <= 4; ++i) {
    const ms = (app.endTime * i) / 4, x = timelineX(ms);
    picture.append(svg('line', { class: 'grid', x1: x, x2: x, y1: 0, y2: bottom }),
      svg('text', { x, y: bottom + 18, 'text-anchor': i === 4 ? 'end' : 'middle' }, `${ms.toFixed(0)} ms`));
  }
  for (let worker = 1; worker <= workers; ++worker) {
    picture.append(svg('text', { x: 0, y: (worker - 1) * rowHeight + barHeight / 2 + 7 }, `Worker ${worker}`));
  }
  for (const task of nodes) {
    if (task.worker === null) continue;
    const x = timelineX(task.start_ms), y = (task.worker - 1) * rowHeight + 2;
    // A small gap between neighbours, and even the shortest task stays visible.
    const barWidth = Math.max(timelineX(task.start_ms + task.duration_ms) - x - 2, 3);
    const size = { x, y, height: barHeight, rx: Math.min(4, barWidth / 2) };
    const bar = svg('g', { 'data-node': task.id, 'data-width': barWidth, onclick: () => selectTask(task.id) },
      svg('rect', { ...size, class: 'ghost', width: barWidth }),   // The whole bar, dim.
      svg('rect', { ...size, class: 'fill', width: 0 }));          // The part already replayed.
    if (barWidth > task.name.length * 7.5 + 10) {
      bar.append(svg('text', { x: x + 6, y: y + barHeight / 2 + 5 }, task.name));
    }
    bar.dataset.base = `bar${critical_path.nodes.includes(task.id) ? ' critical' : ''}`;
    addHover(bar, task.id);
    picture.append(bar);
  }
  picture.append(svg('line', { class: 'playhead', y1: 0, y2: bottom }));
  box.replaceChildren(picture);
  updateReplay();
}

// ---------------------------------------------------------------------------
// 6. Replay of the event log
// ---------------------------------------------------------------------------

// The state of a task at a given time is the state of its last event before that time.
// Without a replay, it is always the final state, which comes from the Result and not from the log.
function stateAt(node, time) {
  if (!app.canReplay) return app.run.nodes[node].state;
  let state = 'pending';
  for (const event of app.history[node]) if (event.t_ms <= time) state = event.state;
  return state;
}

// Shows the moment app.time everywhere. Called for every frame of the animation.
function updateReplay() {
  const { run, time } = app;
  if (!run) return;

  for (const element of document.querySelectorAll('[data-node]')) {
    const id = Number(element.dataset.node), state = stateAt(id, time);
    // Keep the highlighting that the mouse put on it.
    const extra = ['hover', 'selected'].filter((name) => element.classList.contains(name)).join(' ');
    element.setAttribute('class', `${element.dataset.base} ${state} ${extra}`.trim());
    const icon = element.querySelector('.icon');
    if (icon) icon.textContent = ICONS[state];
    const bar = element.querySelector('.fill');
    if (bar) {
      const { start_ms, duration_ms } = run.nodes[id];
      const done = duration_ms > 0 ? (time - start_ms) / duration_ms : Number(time >= start_ms);
      bar.setAttribute('width', Math.max(0, Math.min(1, done)) * element.dataset.width);
    }
  }
  const playhead = document.querySelector('.playhead');
  if (playhead) {
    playhead.setAttribute('x1', timelineX(time));
    playhead.setAttribute('x2', timelineX(time));
  }
  byId('slider').value = time;
  byId('clock').textContent = app.canReplay ? `${time.toFixed(1)} / ${formatMs(app.endTime)}` : '–';
  byId('play').textContent = app.playing ? '❚❚' : '▶';
  byId('play').setAttribute('aria-label', app.playing ? 'Pause' : 'Play');

  updateTask();
  updateLog();
  updateParts();
}

let lastFrame = 0;       // When the previous frame was drawn.
let frameRequested = 0;  // The frame the browser will draw next.

function play() {
  cancelAnimationFrame(frameRequested);  // Never two animations at the same time.
  if (app.time >= app.endTime) app.time = 0;
  app.playing = true;
  lastFrame = performance.now();
  updateReplay();
  frameRequested = requestAnimationFrame(nextFrame);
}

function pause() {
  app.playing = false;
  cancelAnimationFrame(frameRequested);
  updateReplay();
}

// The browser calls this before it draws each frame.
function nextFrame(now) {
  const speed = Number(byId('speed').value);
  app.time = Math.min(app.time + Math.max(0, now - lastFrame) * speed, app.endTime);
  lastFrame = now;
  if (app.time >= app.endTime) app.playing = false;
  updateReplay();
  if (app.playing) frameRequested = requestAnimationFrame(nextFrame);
}

// ---------------------------------------------------------------------------
// 7. Results
// ---------------------------------------------------------------------------

// One line of the time comparison: the bar is the median, the thin line goes from the fastest
// to the slowest run.
function timeRow(label, sample, longest, isMain) {
  const fastest = Math.min(...sample.samples_ms), slowest = Math.max(...sample.samples_ms);
  const percent = (ms) => `${(ms / longest) * 100}%`;
  const row = html('div', { class: 'time-row' },
    html('span', {}, label),
    html('div', { class: `track${isMain ? ' main' : ''}` },
      html('i', { style: `width:${percent(sample.median_ms)}` }),
      html('u', { style: `left:${percent(fastest)};width:${percent(slowest - fastest)}` })),
    html('span', {}, formatMs(sample.median_ms)));
  row.addEventListener('mousemove', (event) => showTooltip(event,
    `${label}\nmedian ${formatMs(sample.median_ms)}\nfastest ${formatMs(fastest)}, slowest ${formatMs(slowest)}`));
  row.addEventListener('mouseleave', () => { byId('tooltip').hidden = true; });
  return row;
}

function hardwareText({ cpu_cores, hardware_threads }) {
  return cpu_cores ? `${cpu_cores} cores, ${hardware_threads} threads` : `${hardware_threads} threads`;
}

// ok is null when the event log is incomplete: the check then proves nothing.
function checkBadge(ok, text) {
  if (ok === null) return html('div', { class: 'check unknown' }, html('b', {}, '?'), `${text}: not verified`);
  return html('div', { class: ok ? 'check' : 'check bad' }, html('b', {}, ok ? '✓' : '✗'), text);
}

function fact(name, value) {
  return [html('dt', {}, name), html('dd', {}, value)];
}

// One worker should need about the same time as no executor at all. If it did not, say so.
function noiseWarning({ one_worker_speedup, sequential, one_worker }) {
  if (one_worker_speedup > 0.9 && one_worker_speedup < 1.1) return [];
  const fastest = (sample) => formatMs(Math.min(...sample.samples_ms));
  return [html('p', { class: 'note', style: 'margin-top:8px' },
    '1 worker should be close to 1×. Other programs probably disturbed this measurement: the fastest runs were ' +
    `${fastest(sequential)} (sequential) and ${fastest(one_worker)} (1 worker).`)];
}

function drawResults() {
  const { run } = app;
  const box = byId('results');
  if (!run.validation.ok) {
    box.replaceChildren(
      checkBadge(false, 'Validation failed'),
      html('p', { style: 'margin-top:12px' }, run.validation.error),
      html('p', { class: 'note', style: 'margin-top:12px' },
        'Each task in the red loop waits for the one before it, so none could ever start. ' +
        'Graph::validate() finds this before anything runs.'));
    return;
  }

  const { timing, checks, critical_path } = run;
  const samples = [timing.sequential, timing.one_worker, timing.parallel];
  const longest = Math.max(...samples.flatMap((sample) => sample.samples_ms));
  const plural = run.workers > 1 ? 'workers' : 'worker';

  const details = html('details', {}, html('summary', {}, 'Topological order'),
    html('p', { class: 'order' }, run.topological_order.map((id) => run.nodes[id].name).join(' → ')));

  // The checks that rely on the event log prove nothing if it is incomplete.
  const fromLog = (ok) => (ok && !app.canReplay ? null : ok);

  box.replaceChildren(
    ...(app.canReplay ? [] : [html('div', { class: 'check unknown' }, html('b', {}, '!'),
      'Incomplete event log. Replay, timeline and critical path are unavailable. Run times and final task states are still valid.')]),
    html('div', { class: 'hero' }, html('b', {}, formatTimes(timing.speedup)),
      html('span', {}, `speedup with ${run.workers} ${plural}`)),
    html('p', { class: 'note' }, 'compared with sequential execution'),

    html('h3', {}, `Run time, median of ${timing.runs} runs`),
    timeRow('Sequential', timing.sequential, longest, false),
    timeRow('1 worker', timing.one_worker, longest, run.workers === 1),
    ...(run.workers > 1 ? [timeRow(`${run.workers} workers`, timing.parallel, longest, true)] : []),
    html('p', { class: 'note' }, 'White line: fastest to slowest run.'),

    html('dl', { class: 'facts' },
      ...fact('1 worker vs sequential', formatTimes(timing.one_worker_speedup)),
      ...fact('Estimated limit, critical path', formatTimes(timing.limit)),
      ...fact('Critical path, 1 worker', formatMs(critical_path.one_worker_ms)),
      ...fact('Critical path, this run', formatMs(app.canReplay ? critical_path.ms : null)),
      ...fact('CPU', hardwareText(run))),
    ...(run.cpu_cores && run.workers > run.cpu_cores ? [html('p', { class: 'note', style: 'margin-top:8px' },
      `${run.workers} workers share ${run.cpu_cores} physical cores, so each task runs slower than with 1 worker.`)] : []),

    ...noiseWarning(timing),

    html('h3', {}, 'Checks on every parallel run'),
    checkBadge(fromLog(checks.parents_first), 'Started after all parents'),
    checkBadge(fromLog(checks.event_sequence), 'One start and one end event per executed task'),
    checkBadge(checks.same_result, 'Same result as sequential'),
    details);
}

// ---------------------------------------------------------------------------
// 8. Task panel
// ---------------------------------------------------------------------------

// The failed task that made this one be skipped.
function failedAncestor(id, seen = new Set()) {
  for (const parent of app.run.nodes[id].deps) {
    if (seen.has(parent)) continue;
    seen.add(parent);
    if (app.run.nodes[parent].state === 'failed') return app.run.nodes[parent].name;
    const found = failedAncestor(parent, seen);
    if (found) return found;
  }
  return null;
}

// The four steps in the life of a task, and whose code does each one.
function taskSteps(id) {
  const { nodes, topological_order, validation } = app.run;
  const task = nodes[id];
  if (!validation.ok) {
    return [
      ['Member 1: validation', 'Graph::validate()',
        validation.cycle.includes(task.name) ? 'Found this task in a cycle and rejected the graph.'
                                             : 'Rejected the graph because other tasks form a cycle.'],
      ['Member 2: ready queue', 'Scheduler', 'Not reached.'],
      ['Member 3: workers', 'DAGExecutor', 'Not reached.'],
      ['Member 4: outputs and event log', 'EventLogger', 'Not reached.'],
    ];
  }
  // Without a replay, no time of this log can be trusted: it may even miss its first event.
  const at = (state) => {
    const event = app.canReplay && app.history[id].find((item) => item.state === state);
    return event ? `at ${formatMs(event.t_ms)}` : '(time unavailable)';
  };
  const skipped = task.state === 'skipped';
  return [
    ['Member 1: validation', 'Graph::validate()',
      `Checked the graph. This task is number ${topological_order.indexOf(id) + 1} of ${nodes.length} in topological order.`],
    ['Member 2: ready queue', task.deps.length ? 'Scheduler::complete_locked()' : 'Scheduler::start_locked()',
      skipped ? `Skipped ${at('skipped')}, because ${failedAncestor(id)} failed.`
              : `${task.deps.length ? 'Last dependency finished' : 'No dependencies'}: ready ${at('ready')}.`],
    ['Member 3: workers', 'DAGExecutor::worker_loop()',
      skipped ? 'No worker ran it.'
              : app.canReplay ? `Worker ${task.worker} started it at ${formatMs(task.start_ms)}.`
                              : 'A worker ran it. Which one, and when, is unavailable.'],
    ['Member 4: outputs and event log', task.state === 'succeeded' ? 'OutputStore, EventLogger' : 'GraphRun, EventLogger',
      app.canReplay ? `Recorded “${task.state}” ${at(task.state)}.` : `Final state “${task.state}”. The event log is incomplete.`],
  ];
}

function drawTask() {
  const box = byId('task');
  if (app.selected === null) {
    box.replaceChildren(html('p', { class: 'empty' }, 'Click a task in the graph or the timeline.'));
    return;
  }
  const task = app.run.nodes[app.selected];
  const ran = didRun(task);
  const recorded = (text) => (!ran ? '–' : app.canReplay ? text : 'unavailable');
  const chips = (ids) => html('div', { class: 'chips' }, ...(ids.length
    ? ids.map((id) => html('button', { type: 'button', onclick: () => selectTask(id) }, app.run.nodes[id].name))
    : [html('span', { class: 'muted' }, 'none')]));

  box.replaceChildren(
    html('div', { class: 'task-title' }, html('b', {}, task.name), html('span', { id: 'task-state' })),
    ...(task.error ? [html('div', { class: 'error-box' }, `Error: ${task.error}`)] : []),
    html('dl', { class: 'facts' },
      ...fact('Worker', ran ? recorded(task.worker) : 'never ran'),
      ...fact('Started at', recorded(formatMs(task.start_ms))),
      ...fact('Duration', recorded(formatMs(task.duration_ms)))),
    html('h3', {}, 'Dependencies'), chips(task.deps),
    html('h3', {}, 'Dependents'), chips(app.dependents[task.id]),
    html('h3', {}, 'Whose code handles it'),
    html('ol', { class: 'steps' }, ...taskSteps(task.id).map(([who, code, text], i) =>
      html('li', {}, html('span', { class: 'num' }, String(i + 1)),
        html('div', {}, html('b', {}, who)),
        html('p', {}, text, html('br'), html('code', {}, code))))));
  updateTask();
}

// Updates the parts of the panel that change during the replay.
function updateTask() {
  const pill = byId('task-state');
  if (app.selected === null || !pill) return;
  const valid = app.run.validation.ok;
  const state = stateAt(app.selected, app.time);
  pill.textContent = valid ? (state === 'pending' ? 'waiting' : state) : 'never ran';
  pill.className = `pill ${valid ? state : 'rejected'}`;
  const now = { pending: 0, ready: 1, running: 2, skipped: 1 }[state] ?? 3;
  document.querySelectorAll('.steps li').forEach((item, i) => {
    item.classList.toggle('now', i === now);
    item.classList.toggle('off', i > now);
  });
}

// ---------------------------------------------------------------------------
// 9. Compare: four real runs, with 1, 2, 4 and 8 workers
// ---------------------------------------------------------------------------

// A comparison belongs to the settings it was made with.
function clearCompare() {
  byId('compare-text').textContent = '';
  byId('compare-body').replaceChildren();
}

async function runCompare() {
  if (app.busy) return;
  const { scenario, fail } = chosenSettings();
  const title = SCENARIO_NAMES[scenario] + (fail ? ', with a failing task' : '');
  const runs = [];
  pause();
  byId('error').hidden = true;
  clearCompare();
  setBusy(true, byId('compare-run'));
  try {
    for (const workers of [1, 2, 4, 8]) {
      byId('compare-text').textContent = `${title}: running with ${workers} worker${workers > 1 ? 's' : ''}…`;
      runs.push(await callBackend(scenario, workers, fail));
      drawCompare(runs);
    }
    byId('compare-text').textContent = `${title}. Each time is the median of ${runs[0].timing.runs} runs on ${hardwareText(runs[0])}.`;
  } catch (error) {
    byId('compare-text').textContent = 'Comparison stopped.';
    showError(error.message);
  }
  setBusy(false, byId('compare-run'));
}

function drawCompare(runs) {
  const limit = runs[0].timing.limit;  // From the request with 1 worker. null: not known.
  const highest = Math.max(limit ?? 0, ...runs.map((run) => run.timing.speedup)) * 1.15;
  const left = 46, width = 560, bottom = 118, top = 6;
  const y = (speedup) => bottom - (speedup / highest) * (bottom - top);

  const chart = svg('svg', { viewBox: `0 0 ${width} 142`, role: 'img', 'aria-label': 'Speedup by number of workers' });
  // The scale starts at 0, with a mark every 1x or 2x.
  for (let mark = 0; mark <= highest; mark += highest > 6 ? 2 : 1) {
    chart.append(svg('line', { class: 'base', x1: left, x2: width, y1: y(mark), y2: y(mark) }),
      svg('text', { class: 'axis', x: left - 8, y: y(mark) + 4, 'text-anchor': 'end' }, `${mark}×`));
  }
  runs.forEach((run, i) => {
    const x = left + 36 + i * 112, speedup = run.timing.speedup, barWidth = 52;
    const fits = bottom - y(speedup) > 24;  // Is the bar tall enough to hold its number?
    const bar = svg('rect', { class: 'bar-fill', x, y: y(speedup), width: barWidth, height: bottom - y(speedup), rx: 4 });
    bar.addEventListener('mousemove', (event) => showTooltip(event,
      `${run.workers} worker${run.workers > 1 ? 's' : ''}: ${formatTimes(speedup)}\n` +
      `sequential ${formatMs(run.timing.sequential.median_ms)}, parallel ${formatMs(run.timing.parallel.median_ms)}`));
    bar.addEventListener('mouseleave', () => { byId('tooltip').hidden = true; });
    chart.append(bar,
      svg('text', { x: x + barWidth / 2, y: y(speedup) + (fits ? 17 : -5), 'text-anchor': 'middle', style: fits ? 'fill:#06122a;font-weight:650' : '' }, formatTimes(speedup)),
      svg('text', { x: x + barWidth / 2, y: bottom + 19, 'text-anchor': 'middle' }, `${run.workers} worker${run.workers > 1 ? 's' : ''}`));
  });
  if (limit !== null) chart.append(svg('line', { class: 'limit', x1: left, x2: width, y1: y(limit), y2: y(limit) }),
    svg('text', { x: left + 6, y: y(limit) - 6 }, `Estimated critical-path limit ${formatTimes(limit)}`));

  const cell = (value) => html('td', {}, value);
  const table = html('table', {},
    html('tr', {}, ...['Workers', 'Sequential', '1 worker', 'N workers', 'Speedup'].map((name) => html('th', {}, name))),
    ...runs.map(({ workers, timing }) => html('tr', {}, cell(workers), cell(formatMs(timing.sequential.median_ms)),
      cell(formatMs(timing.one_worker.median_ms)), cell(formatMs(timing.parallel.median_ms)), cell(formatTimes(timing.speedup)))));
  byId('compare-body').replaceChildren(
    html('div', {}, html('p', {}, 'Speedup compared with sequential execution'), chart), table);
}

// ---------------------------------------------------------------------------
// 10. Event log
// ---------------------------------------------------------------------------

function drawLog() {
  const { run } = app;
  if (!run.validation.ok) {
    byId('log').replaceChildren(html('p', { class: 'empty' }, 'No events: the graph was rejected before execution.'));
    return;
  }
  const warning = app.canReplay ? [] : [html('p', { class: 'empty' }, 'Incomplete: some events are missing, so this log cannot be replayed.')];
  byId('log').replaceChildren(...warning, html('ol', {}, ...run.events.map((event) =>
    html('li', { 'data-time': event.t_ms, onclick: () => { if (app.canReplay) seek(event.t_ms); } },
      html('span', {}, formatMs(event.t_ms)),
      html('span', {}, run.nodes[event.node].name),
      html('span', { class: event.state }, event.state + (event.worker ? `, worker ${event.worker}` : ''))))));
}

function updateLog() {
  if (byId('log').hidden) return;
  let latest = null;
  for (const line of document.querySelectorAll('#log li')) {
    const past = !app.canReplay || Number(line.dataset.time) <= app.time;
    line.classList.toggle('past', past);
    line.classList.remove('latest');
    if (past && app.canReplay) latest = line;
  }
  if (latest) latest.classList.add('latest');
}

function seek(time) {
  app.time = time;
  pause();
}

// ---------------------------------------------------------------------------
// 11. How it works: the four parts of the project
// ---------------------------------------------------------------------------

const PARTS = [
  { member: 'Member 1', name: 'Graph and validation', files: 'src/graph',
    text: 'Stores the tasks and their dependencies. Finds cycles, and computes the topological order.',
    detail: 'Graph::add() adds a task. Graph::validate() uses Kahn’s algorithm: take the tasks without dependencies, remove them, repeat. If some tasks are left, they contain a cycle, and the error names its path.' },
  { member: 'Member 2', name: 'Scheduler', files: 'src/scheduler',
    text: 'Decides when a task is ready, and which tasks are skipped after a failure.',
    detail: 'Scheduler::complete_locked() counts down the unfinished dependencies of each dependent. At zero, the task goes into the ready queue. After a failure, it marks all the tasks that depend on it as skipped.' },
  { member: 'Member 3', name: 'Executor and thread pool', files: 'src/executor',
    text: 'The worker threads. Each one takes a ready task, runs it, and takes the next.',
    detail: 'DAGExecutor::worker_loop() sleeps on a condition variable until the ready queue has work. One mutex protects the shared state, and it is released while a task runs. FairQueue shares the workers between several runs.' },
  { member: 'Member 4', name: 'Run, outputs and event log', files: 'src/run',
    text: 'Keeps the state of a run, passes outputs between tasks, and records every event.',
    detail: 'GraphRun holds the state of one execution. OutputStore keeps an output until its last consumer has finished. EventLogger records when each task changed state: this page replays exactly that log.' },
];

function drawParts() {
  byId('parts').append(...PARTS.map((part, i) =>
    html('button', { type: 'button', 'data-part': i, onclick: () => choosePart(i) },
      html('small', {}, part.member), html('b', {}, part.name))));
  byId('how').append(
    html('ol', {}, ...PARTS.map((part, i) => html('li', {},
      html('button', { type: 'button', class: 'how-part', 'data-part': i, onclick: () => choosePart(i) },
        html('small', {}, part.member), html('b', {}, part.name), html('p', {}, part.text))))),
    html('p', { id: 'how-detail', class: 'muted' }, 'Click a part for more. The lit parts are working at this moment of the replay.'));
}

function choosePart(i) {
  openTab('bottom', 'how');
  document.querySelectorAll('.how-part').forEach((element, k) => element.classList.toggle('chosen', k === i));
  byId('how-detail').replaceChildren(html('b', {}, `${PARTS[i].name}: `), `${PARTS[i].detail} `, html('code', {}, PARTS[i].files));
}

// Which parts are working now? A part stays lit for a moment after its event, long enough to see.
function updateParts() {
  const { run, time } = app;
  const visibleMs = 400 * Number(byId('speed').value);
  const recent = (run.events || []).filter((event) => event.t_ms <= time && event.t_ms > time - visibleMs);
  const recently = (...states) => recent.some((event) => states.includes(event.state));
  const running = run.nodes.some((task) => stateAt(task.id, time) === 'running');
  const active = run.validation.ok && !app.canReplay ? [] : [
    !run.validation.ok || time < visibleMs,       // Validation happens just before the run.
    recently('ready', 'skipped'),
    running,
    recently('succeeded', 'failed', 'skipped'),
  ];
  for (const element of document.querySelectorAll('[data-part]')) {
    element.classList.toggle('active', Boolean(active[element.dataset.part]));
  }
}

// ---------------------------------------------------------------------------
// 12. Start
// ---------------------------------------------------------------------------

function openTab(group, name) {
  for (const button of document.querySelectorAll(`[data-tabs=${group}] button`)) {
    const isOpen = button.dataset.tab === name;
    button.classList.toggle('on', isOpen);
    byId(button.dataset.tab).hidden = !isOpen;
  }
  if (name === 'timeline') drawTimeline();
  if (name === 'log' && app.run) updateLog();
}

for (const button of document.querySelectorAll('[data-tab]')) {
  button.addEventListener('click', () =>
    openTab(button.closest('[data-tabs]').dataset.tabs, button.dataset.tab));
}
byId('controls').addEventListener('submit', runScenario);
byId('controls').addEventListener('change', (event) => {
  byId('run').classList.add('changed');
  // The number of workers does not matter: a comparison always runs all four.
  if (event.target.name !== 'workers') clearCompare();
  updateControls();
});
byId('compare-run').addEventListener('click', runCompare);
byId('error-close').addEventListener('click', () => { byId('error').hidden = true; });
byId('show-critical').addEventListener('change', (event) =>
  document.body.classList.toggle('show-critical', event.target.checked));
byId('play').addEventListener('click', () => (app.playing ? pause() : play()));
byId('slider').addEventListener('input', (event) => seek(Number(event.target.value)));
addEventListener('resize', () => { if (!byId('timeline').hidden) drawTimeline(); });

drawParts();
updateControls();
