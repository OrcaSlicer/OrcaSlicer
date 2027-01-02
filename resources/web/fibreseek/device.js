// Device page of the FibreSeeker 3. The page has no network access to the printer's API of its own: it asks the
// slicer, which sends the request to the print host of the printer preset (FibreSeekPrinterWebViewHandler), so the
// browser's cross-origin rules never apply. Pictures (camera, thumbnails) load straight from the printer.
//
// The printer's own macros do the work. T0 is the composite head, T1 the plastic head. "extruder2" is the fibre feed
// motor: its temperature sensor is a dummy that always reads about 201 °C, so it is never read here.
'use strict';

const $ = id => document.getElementById(id);
const params = new URLSearchParams(location.search);
const API = params.get('api') || '';   // where Moonraker answers, for thumbnails
const WEB = params.get('web') || API;  // the printer's web dashboard, which also serves the camera

const HEATERS = [
  { key: 'extruder',               name: 'Composite nozzle', note: 'T0', max: 380, set: t => `SET_HEATER_TEMPERATURE HEATER=extruder TARGET=${t}` },
  { key: 'extruder1',              name: 'Plastic nozzle',   note: 'T1', max: 380, set: t => `SET_HEATER_TEMPERATURE HEATER=extruder1 TARGET=${t}` },
  { key: 'heater_bed',             name: 'Bed',              note: '',   max: 130, set: t => `SET_HEATER_TEMPERATURE HEATER=heater_bed TARGET=${t}` },
  // M141 also works the blinds and the circulation fan.
  { key: 'heater_generic chamber', name: 'Chamber',          note: '',   max: 80,  set: t => `M141 S${t}` },
];
// index and head are the I and T of LOAD_FILAMENT and UNLOAD_FILAMENT.
const FEEDS = [
  { index: 0, head: 0, spool: 'F',  name: 'Fibre',             into: 'Composite head', sensor: 'filament_switch_sensor filament_sensor',   side: 'left' },
  { index: 1, head: 0, spool: 'P1', name: 'Composite plastic', into: 'Composite head', sensor: 'filament_switch_sensor filament_sensor_1', side: 'left' },
  { index: 2, head: 1, spool: 'P2', name: 'Plastic',           into: 'Plastic head',   sensor: 'filament_switch_sensor filament_sensor_3', side: 'right' },
];
// p is the P of the printer's M106 macro. The fans without one are run by the printer.
const FANS = [
  { key: 'fan_generic fan3', name: 'Plastic cooling', p: 1 },
  { key: 'fan_generic fan4', name: 'Fibre cooling',   p: 2 },
  { key: 'fan_generic fan5', name: 'Air filter',      p: 0 },
  { key: 'fan_generic fan7', name: 'Exhaust',         p: 5 },
  { key: 'fan_generic fan6', name: 'Chamber circulation' },
];
const LIGHT = 'output_pin MAIN_LED';
const DOOR = 'filament_switch_sensor door_hall_sensor';
const FEED_STATE = 'gcode_macro _LOAD_UNLOAD_VARIABLES';
const PAUSE = 'gcode_macro PAUSE';
const OBJECTS = ['webhooks', 'print_stats', 'virtual_sdcard', 'idle_timeout', 'toolhead', 'gcode_move', 'filament_drying',
  'save_variables', LIGHT, DOOR, FEED_STATE, PAUSE, ...HEATERS.map(h => h.key), ...FEEDS.map(f => f.sensor), ...FANS.map(f => f.key)];

// Where the head may be sent by hand. The parking docks and the brush lie outside the bed, and a Z below 0 would press
// the nozzle into it.
const JOG_RANGE = { X: [0, 300], Y: [0, 300], Z: [0, 245] };
const JOG_SPEED = { X: 6000, Y: 6000, Z: 600 };

const PREP_STAGES = { heating_bed: 'heating the bed', heating_nozzle: 'heating the nozzle', cleaning: 'cleaning the nozzle',
  leveling: 'levelling the bed',
  homing: 'homing and levelling the bed', ready: 'starting' };
const FEED_STEPS = { 10: 'Heating the nozzle', 11: 'Insert the material into the feeder', 12: 'Material detected', 20: 'Feeding to the head',
  22: 'Pushing material through the nozzle', 30: 'Is material coming out of the nozzle?', 31: 'Feeding a little more',
  40: 'Clean the nozzle, then confirm', 41: 'Brushing the nozzle', 50: 'Heating the nozzle', 51: 'Pulling the material out' };
const BUSY_STATES = { calibration: 'Calibrating', load_unload: 'Loading or unloading material', maintenance: 'In maintenance' };

let S = null;             // the printer's last status, null while it cannot be reached
let running = '';         // the command that waits for the printer's answer
let step = 10;
let folder = 'gcodes';
let meta = null, metaFor = '';
let heights = [];
let spools = {}, materials = {};

// ---- Requests, through the slicer --------------------------------------------------------------------------------

const waiting = new Map();
let lastId = 0;

function post(message) {
  if (!window.wx) throw new Error('This page only works inside the slicer.');
  window.wx.postMessage(JSON.stringify(message));
}

function request(verb, path, body) {
  return new Promise((resolve, reject) => {
    const id = ++lastId;
    // A command may take minutes to be answered (homing, loading); a query may not.
    const timer = verb === 'GET' ? setTimeout(() => { waiting.delete(id); reject(new Error('The printer does not answer.')); }, 15000) : 0;
    waiting.set(id, { resolve, reject, timer });
    try {
      post({ method: 'request', id, verb, path, body });
    } catch (e) {
      clearTimeout(timer);
      waiting.delete(id);
      reject(e);
    }
  });
}

window.FibreSeekReply = reply => {
  const w = waiting.get(reply.id);
  if (!w) return;
  waiting.delete(reply.id);
  clearTimeout(w.timer);
  let data = null;
  try { data = JSON.parse(reply.body); } catch (e) { /* not JSON: the error text below says what happened */ }
  if (reply.status >= 200 && reply.status < 300 && data) w.resolve('result' in data ? data.result : data); // a file's own content comes bare
  else w.reject(new Error(errorText(data, reply)));
};

function errorText(data, reply) {
  let text = data && data.error && data.error.message;
  if (!text) return reply.error || `The printer answered with an error (HTTP ${reply.status}).`;
  // Klipper's errors arrive as a printed dictionary inside the message.
  const inner = /'message': ['"](.+?)['"]\s*[,}]/.exec(text);
  if (inner) text = inner[1];
  return text.replace(/\\n/g, '\n');
}

const get = path => request('GET', path);

// ---- What the printer is doing -----------------------------------------------------------------------------------

function feedStep() {
  const s = S && S[FEED_STATE] ? S[FEED_STATE].load_step : 0;
  return s && s < 90 ? s : 0;
}

function phase() {
  if (!S) return 'offline';
  if (S.webhooks.state !== 'ready') return 'down';
  const state = S.print_stats.state;
  if (state === 'printing' || state === 'paused' || state === 'pausing') return state;
  if (state === 'precheck' || state === 'preprinting') return 'preparing';
  if (feedStep()) return 'feeding';
  if (S.filament_drying && S.filament_drying.state !== 'idle') return 'drying';
  return ['standby', 'complete', 'cancelled', 'error'].includes(state) ? 'idle' : 'busy';
}

const moving = () => S.idle_timeout.state === 'Printing';

// Whether an action may be sent now. Anything not known to be safe in a state is refused in it.
const ALLOWED = {
  motion:  p => p === 'idle' && !moving() && !running,
  tool:    p => ALLOWED.motion(p) && homed('XYZ'),
  feed:    p => p === 'idle' && !moving() && !running,
  confirm: p => p === 'feeding',
  start:   p => p === 'idle' && !moving() && !running,
  setting: p => p === 'idle' || p === 'printing' || p === 'paused',
  pause:   p => p === 'printing' && S.virtual_sdcard.is_start_move !== false,
  resume:  p => p === 'paused',
  cancel:  p => p === 'printing' || p === 'paused' || p === 'preparing',
  estop:   p => p !== 'offline',
};
const allowed = kind => ALLOWED[kind](phase());
const homed = axes => [...axes].every(a => S.toolhead.homed_axes.includes(a.toLowerCase()));

async function refresh() {
  try {
    S = (await get('printer/objects/query?' + OBJECTS.map(encodeURIComponent).join('&'))).status;
  } catch (e) {
    S = null;
    offlineReason = e.message;
  }
}
let offlineReason = '';

// Sends one command. The state is read again first: the print may have been started or stopped at the printer since the
// last update, and a command must not reach a printer that is no longer in the state the person saw.
async function send(kind, label, path, body) {
  await refresh();
  if (!S || !allowed(kind)) {
    render();
    toast(S ? `Not sent: the printer is now ${describe().toLowerCase()}.` : 'Not sent: the printer does not answer.', true);
    return false;
  }
  const slow = kind === 'motion' || kind === 'tool' || kind === 'feed' || kind === 'start';
  if (slow) running = label;
  render();
  try {
    await request('POST', path, body || {});
    return true;
  } catch (e) {
    toast(`${label}: ${e.message}`, true);
    return false;
  } finally {
    if (slow) running = '';
    await refresh();
    render();
  }
}
const gcode = (kind, label, script) => send(kind, label, 'printer/gcode/script', { script });

// ---- Drawing -----------------------------------------------------------------------------------------------------

function el(tag, props, ...children) {
  const e = Object.assign(document.createElement(tag), props);
  e.append(...children);
  return e;
}

function toast(text, bad) {
  const t = $('toast');
  t.textContent = text;
  t.className = bad ? 'bad' : '';
  t.hidden = false;
  clearTimeout(toast.timer);
  toast.timer = setTimeout(() => { t.hidden = true; }, bad ? 9000 : 4000);
}

// Asks before an action. Resolves to true only for the confirming button.
function ask(title, body, yes, danger) {
  const d = $('dialog');
  if (d.open) return Promise.resolve(false);
  $('dialog-title').textContent = title;
  $('dialog-body').replaceChildren(...body.map(b => typeof b === 'string' ? el('p', { textContent: b }) : b));
  $('dialog-yes').textContent = yes;
  $('dialog-yes').className = danger ? 'danger' : 'primary';
  d.returnValue = 'no';
  d.showModal();
  $('dialog-no').focus();
  return new Promise(resolve => d.addEventListener('close', () => resolve(d.returnValue === 'yes'), { once: true }));
}

function duration(seconds) {
  const m = Math.round(seconds / 60);
  return m < 60 ? `${m} min` : `${Math.floor(m / 60)} h ${String(m % 60).padStart(2, '0')} min`;
}
const basename = path => path.split('/').pop();
const degrees = v => typeof v === 'number' ? `${Math.round(v)}°` : '–';

function describe() {
  const stats = S && S.print_stats;
  switch (phase()) {
    case 'offline':   return 'Offline';
    case 'down':      return 'Not ready';
    case 'printing':  return 'Printing';
    case 'paused':    return 'Paused';
    case 'pausing':   return 'Pausing';
    case 'preparing': {
      const stage = stats.info && stats.info.prep_stage;
      return 'Preparing' + (stage ? `: ${PREP_STAGES[stage] || stage}` : '');
    }
    case 'feeding':   return BUSY_STATES.load_unload;
    case 'drying':    return 'Drying filament';
    case 'busy':      return BUSY_STATES[stats.state] || 'Busy';
  }
  if (running) return running;
  if (moving()) return 'Busy';
  return { complete: 'Print finished', cancelled: 'Print cancelled', error: 'Print failed' }[stats.state] || 'Ready';
}

function buildControls() {
  for (const h of HEATERS) {
    const input = el('input', { type: 'number', min: 0, max: h.max, step: 1, title: `Target, up to ${h.max} °C` });
    const set = el('button', { textContent: 'Set', title: `Set the target of: ${h.name}` });
    const off = el('button', { textContent: 'Off', title: `Turn off: ${h.name}` });
    h.now = el('span', { className: 'now' });
    h.row = el('div', { className: 'row' }, el('span', { className: 'name', textContent: h.name + (h.note ? ` (${h.note})` : '') }), h.now, '/', input, set, off);
    h.input = input;
    h.buttons = [set, off];
    const apply = () => setTemperature(h, input.value === '' ? NaN : Number(input.value));
    set.onclick = apply;
    input.onkeydown = e => { if (e.key === 'Enter') apply(); };
    input.oninput = () => { input.dataset.edited = '1'; };
    // A value typed but not set gives way to the printer's own after a moment.
    input.onblur = () => setTimeout(() => { if (document.activeElement !== input) delete input.dataset.edited; }, 5000);
    off.onclick = () => setTemperature(h, 0);
    $('heaters').append(h.row);
  }
  for (const f of FEEDS) {
    f.lamp = el('span', { className: 'lamp' });
    f.info = el('small');
    f.load = el('button', { textContent: 'Load', title: `Load: ${f.name}`, onclick: () => feed(f, true) });
    f.unload = el('button', { textContent: 'Unload', title: `Unload: ${f.name}`, onclick: () => feed(f, false) });
    $('feeds').append(el('div', { className: 'row' }, f.lamp, el('span', { className: 'name' }, f.name, f.info), f.load, f.unload));
  }
  for (const f of FANS) {
    f.pct = el('span', { className: 'pct' });
    f.slider = el('input', { type: 'range', min: 0, max: 100, step: 5, disabled: true, title: f.p === undefined ? 'Run by the printer' : f.name });
    f.slider.oninput = () => { f.held = true; f.pct.textContent = `${f.slider.value} %`; };
    f.slider.onchange = async () => {
      await gcode('setting', f.name, `M106 P${f.p} S${Math.round(f.slider.value * 2.55)}`);
      f.held = false;
      render();
    };
    $('fans').append(el('div', { className: 'row' }, el('span', { className: 'name', textContent: f.name }), f.slider, f.pct));
  }
}

function render() {
  const p = phase();
  $('state-text').textContent = describe();
  $('state-dot').className = 'dot ' + ({ offline: 'bad', down: 'bad', printing: 'run', idle: running ? 'wait' : 'ok' }[p] || 'wait');
  $('estop').disabled = !allowed('estop');

  const banner = $('banner');
  const problem = !S ? `The printer cannot be reached. ${offlineReason}`
    : p === 'down' ? S.webhooks.state_message
    : p === 'paused' && S[PAUSE].pause_error_message && S[PAUSE].pause_error_message !== 'None' ? S[PAUSE].pause_error_message
    : S.print_stats.state === 'error' ? S.print_stats.message : '';
  banner.textContent = problem || '';
  banner.hidden = !problem;

  const door = S && S[DOOR];
  $('door').hidden = !door;
  if (door) {
    $('door').textContent = door.filament_detected ? 'Door closed' : 'Door open';
    $('door').className = 'chip' + (door.filament_detected ? '' : ' warn');
  }
  const light = $('light');
  light.disabled = !allowed('setting');
  light.setAttribute('aria-pressed', String(!!S && S[LIGHT].value > 0));

  renderJob(p);
  renderControls();
  document.querySelectorAll('.file .print').forEach(b => { b.disabled = !allowed('start'); });
}

function renderJob(p) {
  const active = ['printing', 'paused', 'pausing', 'preparing'].includes(p);
  const stats = S && S.print_stats;
  // While it prepares, the printer has the file's name only in its saved variables.
  const file = active ? stats.filename || S.save_variables.variables.printing_info_filename || '' : '';
  loadMeta(file);
  const m = file && metaFor === file ? meta : null;

  $('job-name').textContent = active ? basename(file) || 'Print' : !S ? 'No connection'
    : stats.filename && stats.state !== 'standby' ? `${describe()}: ${basename(stats.filename)}` : 'No print running';

  const thumb = $('job-thumb');
  const src = m ? thumbnail(m, file, 200) : '';
  if (thumb.dataset.src !== src) {
    thumb.dataset.src = src;
    if (src) thumb.src = src; else thumb.removeAttribute('src');
  }
  thumb.hidden = !src;

  const facts = [];
  let progress = 0;
  if (active && p !== 'preparing') {
    progress = fileProgress(m);
    const done = stats.print_duration;
    const layer = layers(m);
    if (layer) facts.push(['Layer', layer]);
    facts.push(['Elapsed', duration(stats.total_duration)]);
    const left = timeLeft(m, progress, done);
    if (left !== null) {
      facts.push(['Left', duration(left)]);
      if (p === 'printing')
        facts.push(['Done at', new Date(Date.now() + left * 1000).toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' })]);
    }
    if (stats.u_filament_used > 0) facts.push(['Fibre fed', `${(stats.u_filament_used / 1000).toFixed(2)} m`]);
  } else if (active) {
    const stage = stats.info && stats.info.prep_stage;
    facts.push(['Now', stage ? PREP_STAGES[stage] || stage : 'checking']);
    if (m && m.estimated_time) facts.push(['Print time', duration(m.estimated_time)]);
  }
  $('job-facts').replaceChildren(...facts.map(([k, v]) => el('span', {}, k + ' ', el('b', { textContent: v }))));
  $('job-percent').textContent = active && p !== 'preparing' ? `${Math.floor(progress * 100)} %` : '';
  $('job-bar').hidden = !active;
  $('job-bar').firstElementChild.style.width = `${progress * 100}%`;

  $('pause').hidden = !(p === 'printing' || p === 'pausing');
  $('pause').disabled = !allowed('pause');
  $('resume').hidden = p !== 'paused';
  $('cancel').hidden = !active;
  $('cancel').disabled = !allowed('cancel');
  $('choose').hidden = active || !S;
}

// How much of the file's moves are done: its header and footer hold thumbnails and settings.
function fileProgress(m) {
  const card = S.virtual_sdcard;
  const start = m && m.gcode_start_byte, end = m && m.gcode_end_byte;
  const p = start >= 0 && end > start ? (card.file_position - start) / (end - start) : card.progress;
  return Math.min(1, Math.max(0, p || 0));
}

function layers(m) {
  const info = S.print_stats.info || {};
  const total = info.total_layer || (m && m.layer_count) || 0;
  let current = info.current_layer;
  // Files that do not report their layer: work it out from the height.
  if (typeof current !== 'number' && m && m.layer_height && S.virtual_sdcard.is_start_move !== false) {
    // The lowest of the last few heights: the head lifts between moves.
    heights = [...heights.slice(-4), S.gcode_move.gcode_position[2]];
    const z = Math.min(...heights);
    current = Math.max(1, Math.round((z - (m.first_layer_height || m.layer_height)) / m.layer_height) + 1);
    if (total) current = Math.min(current, total);
  }
  return typeof current === 'number' ? (total ? `${current} / ${total}` : String(current)) : '';
}

function timeLeft(m, progress, done) {
  if (m && m.estimated_time) return m.estimated_time * (1 - progress);
  return progress > 0.02 ? done * (1 - progress) / progress : null;
}

function renderControls() {
  const setting = allowed('setting'), motion = allowed('motion'), tool = allowed('tool'), feeding = allowed('feed');
  const head = S ? S.toolhead.extruder : '';
  const composite = head === 'extruder' || head === 'extruder2';

  for (const h of HEATERS) {
    const v = S && S[h.key];
    h.now.textContent = degrees(v && v.temperature);
    h.row.classList.toggle('heating', !!v && v.target > 0);
    h.row.classList.toggle('active', !!S && (h.key === 'extruder' ? composite : h.key === head));
    h.input.disabled = !setting;
    h.buttons[0].disabled = !setting;
    h.buttons[1].disabled = !setting || !v || !v.target;
    if (v && document.activeElement !== h.input && !h.input.dataset.edited) h.input.value = Math.round(v.target);
  }

  const pos = S && S.gcode_move.gcode_position;
  $('position').textContent = pos ? ['X', 'Y', 'Z'].map((a, i) => `${a} ${homed(a) ? pos[i].toFixed(1) : '?'}`).join('   ') : '';
  document.querySelectorAll('[data-jog]').forEach(b => { b.disabled = !motion || !homed(b.dataset.jog[0]); });
  $('home').disabled = !motion;
  document.querySelectorAll('[data-step]').forEach(b => b.classList.toggle('on', Number(b.dataset.step) === step));
  document.querySelectorAll('[data-tool]').forEach(b => {
    const on = !!S && (b.dataset.tool === 'T0' ? composite : head === 'extruder1');
    b.classList.toggle('on', on);
    b.disabled = !tool || on;
  });
  const p = phase();
  $('motion-note').textContent = !S ? '' : motion ? (homed('XYZ') ? '' : 'Home the printer before moving it.')
    : p === 'idle' ? 'Waiting for the printer to finish its last move.' : 'Movement is locked while the printer is working.';

  const at = feedStep();
  for (const f of FEEDS) {
    const sensor = S && S[f.sensor];
    f.lamp.classList.toggle('on', !!sensor && sensor.filament_detected);
    f.lamp.title = !sensor ? '' : sensor.filament_detected ? 'Material detected' : 'No material detected';
    const spool = spools[f.spool], material = spool && materials[spool.material_id];
    f.info.textContent = [material && material.name, sensor && (sensor.filament_detected ? 'loaded' : 'empty'), f.into].filter(Boolean).join(' · ');
    f.load.disabled = f.unload.disabled = !feeding;
  }
  renderFeedStep(at);

  for (const f of FANS) {
    const v = S && S[f.key];
    f.slider.disabled = f.p === undefined || !setting;
    if (f.held) continue;
    const percent = v ? Math.round(v.speed * 100) : 0;
    f.slider.value = percent;
    f.pct.textContent = v ? `${percent} %` : '–';
  }
}

function renderFeedStep(at) {
  const box = $('feed-step');
  box.hidden = !at;
  if (box.dataset.at === String(at)) return;
  box.dataset.at = at;
  if (!at) return;
  const f = FEEDS[S[FEED_STATE].load_unload_index];
  const button = (text, script, primary) => el('button', { textContent: text, className: primary ? 'primary' : '', onclick: () => gcode('confirm', text, script) });
  const buttons = [button('Stop', 'EXIT_LOADUNLOAD')];
  if (at === 30) buttons.push(button('No, feed more', 'CONTINUE_LOAD'));
  if (at === 22 || at === 30) buttons.push(button('Material is coming out', 'CONFIRM_EXTRUDED', true));
  if (at === 40) buttons.push(button('The nozzle is clean', 'CONFIRM_CLEANED', true));
  box.replaceChildren(el('strong', { textContent: f ? `${f.name}: ` : '' }), FEED_STEPS[at] || 'Working', el('div', { className: 'actions' }, ...buttons));
}

// ---- Actions -----------------------------------------------------------------------------------------------------

async function setTemperature(h, target) {
  const v = Math.round(target);
  if (!(v >= 0 && v <= h.max)) return toast(`${h.name}: enter a temperature from 0 to ${h.max} °C.`, true);
  if (phase() !== 'idle' && !await ask(`${h.name}: ${v ? `${v} °C` : 'off'}?`, ['A print is in progress. This changes its temperature.'], 'Change it', true)) {
    delete h.input.dataset.edited;
    return render();
  }
  delete h.input.dataset.edited;
  h.input.blur();
  await gcode('setting', h.name, h.set(v));
}

function jog(axis, sign) {
  const now = S.gcode_move.gcode_position['XYZ'.indexOf(axis)];
  const [min, max] = JOG_RANGE[axis];
  const target = now + sign * step;
  if (sign > 0 ? target > max : target < min)
    return toast(`${axis} can be moved from ${min} to ${max} mm here. Use a smaller step.`, true);
  // The same lines the printer's own dashboard sends for a move.
  gcode('motion', 'Moving', `SAVE_GCODE_STATE NAME=_ui_movement\nG91\nG1 ${axis}${sign * step} F${JOG_SPEED[axis]}\nRESTORE_GCODE_STATE NAME=_ui_movement`);
}

async function feed(f, load) {
  const saved = S.save_variables.variables[`material_info_${f.side}_filament_load_temperature`];
  const temperature = el('input', { type: 'number', min: 180, max: 380, value: Math.round(saved || 250) });
  const fresh = el('input', { type: 'radio', name: 'where', checked: true });
  const body = [
    el('label', {}, 'Nozzle temperature (°C)', temperature),
    ...(load ? [
      el('label', {}, fresh, 'New material: I will insert it into the feeder'),
      el('label', {}, el('input', { type: 'radio', name: 'where' }), 'Already in the head: only push it through the nozzle'),
    ] : []),
    `The ${f.into.toLowerCase()} heats up and moves. Keep your hands out of the printer.`,
  ];
  if (!await ask(`${load ? 'Load' : 'Unload'} ${f.name.toLowerCase()}?`, body, load ? 'Load' : 'Unload')) return;
  const t = Math.round(Number(temperature.value));
  if (!(t >= 180 && t <= 380)) return toast('Enter a temperature from 180 to 380 °C.', true);
  const target = `I=${f.index} T=${f.head} S=${t}`;
  gcode('feed', `${load ? 'Loading' : 'Unloading'} ${f.name.toLowerCase()}`, load ? `LOAD_FILAMENT ${target} L=${fresh.checked ? 0 : 1}` : `UNLOAD_FILAMENT ${target}`);
}

function bindActions() {
  $('advanced').onclick = () => { try { post({ method: 'advanced' }); } catch (e) { toast(e.message, true); } };
  $('estop').onclick = async () => {
    if (await ask('Emergency stop?', ['The printer stops at once. A running print is lost, and the printer has to be restarted from its Advanced dashboard.'], 'Stop now', true))
      send('estop', 'Emergency stop', 'printer/emergency_stop');
  };
  $('light').onclick = () => gcode('setting', 'Light', `SET_PIN PIN=MAIN_LED VALUE=${S[LIGHT].value > 0 ? '0.00' : '1.00'}`);

  $('pause').onclick = async () => {
    const fibre = S.toolhead.extruder !== 'extruder1';
    if (await ask('Pause the print?', [fibre ? 'The composite head is printing: the printer cuts the fibre, lowers the bed and parks the head.' : 'The printer lowers the bed and parks the head.'], 'Pause'))
      send('pause', 'Pause', 'printer/print/pause');
  };
  $('resume').onclick = async () => {
    if (await ask('Resume the print?', ['The head heats up, cleans its nozzle and goes back to the part.'], 'Resume'))
      send('resume', 'Resume', 'printer/print/resume');
  };
  $('cancel').onclick = async () => {
    const preparing = phase() === 'preparing';
    if (await ask('Cancel the print?', ['The print cannot be continued afterwards.', ...(preparing ? ['The printer may finish its current preparation step first.'] : [])], 'Cancel the print', true))
      send('cancel', 'Cancel', 'printer/print/cancel');
  };
  $('choose').onclick = $('tab-files').onclick = () => showTab('files');
  $('tab-control').onclick = () => showTab('control');

  $('home').onclick = () => gcode('motion', 'Homing', 'G28');
  document.querySelectorAll('[data-jog]').forEach(b => { b.onclick = () => jog(b.dataset.jog[0], b.dataset.jog[1] === '+' ? 1 : -1); });
  document.querySelectorAll('[data-step]').forEach(b => { b.onclick = () => { step = Number(b.dataset.step); render(); }; });
  document.querySelectorAll('[data-tool]').forEach(b => { b.onclick = () => gcode('tool', 'Switching heads', b.dataset.tool); });

  $('refresh').onclick = listFiles;
  $('folder-up').onclick = () => { folder = folder.slice(0, folder.lastIndexOf('/')); listFiles(); };
}

// ---- Files -------------------------------------------------------------------------------------------------------

function showTab(name) {
  for (const t of ['control', 'files']) {
    $(t).hidden = t !== name;
    $(`tab-${t}`).setAttribute('aria-selected', String(t === name));
  }
  if (name === 'files') listFiles();
}

const encodePath = path => path.split('/').map(encodeURIComponent).join('/');

// The URL of the smallest thumbnail at least `size` wide, else of the largest one.
function thumbnail(m, file, size) {
  const all = [...(m.thumbnails || [])].sort((a, b) => a.width - b.width);
  const t = all.find(x => x.width >= size) || all[all.length - 1];
  if (!t) return '';
  const dir = file.includes('/') ? file.slice(0, file.lastIndexOf('/') + 1) : '';
  return `${API}server/files/gcodes/${encodePath(dir + t.relative_path)}`;
}

function loadMeta(file) {
  if (file === metaFor) return;
  metaFor = file;
  heights = [];
  meta = null;
  if (file) get(`server/files/metadata?filename=${encodeURIComponent(file)}`).then(m => { if (metaFor === file) meta = m; }, () => {});
}

async function listFiles() {
  const list = $('file-list'), at = folder;
  let dir;
  try {
    dir = await get(`server/files/directory?path=${encodeURIComponent(folder)}&extended=true`);
  } catch (e) {
    list.replaceChildren(el('p', { className: 'note', textContent: `The files cannot be listed. ${e.message}` }));
    return;
  }
  if (at !== folder) return;
  $('folder-up').hidden = folder === 'gcodes';
  $('folder').textContent = folder === 'gcodes' ? 'Files on the printer' : basename(folder);
  const rows = dir.dirs.filter(d => !d.dirname.startsWith('.')).sort((a, b) => a.dirname.localeCompare(b.dirname)).map(d =>
    el('div', { className: 'file' }, el('span', { className: 'noimg', textContent: '▤' }), el('span', { className: 'what' }, el('div', { textContent: d.dirname })),
      el('button', { textContent: 'Open', title: `Open: ${d.dirname}`, onclick: () => { folder += `/${d.dirname}`; listFiles(); } })));
  const files = dir.files.filter(f => /\.(gcode|g|gco|ufp|nc)$/i.test(f.filename)).sort((a, b) => b.modified - a.modified);
  for (const f of files) {
    const path = `${folder}/${f.filename}`.slice('gcodes/'.length);
    rows.push(el('div', { className: 'file' }, picture(f, path), el('span', { className: 'what' }, el('div', { textContent: f.filename, title: f.filename }), el('small', { textContent: facts(f) })),
      el('button', { className: 'print', textContent: 'Print', title: `Print: ${f.filename}`, disabled: !allowed('start'), onclick: () => startPrint(f, path) })));
  }
  list.replaceChildren(...(rows.length ? rows : [el('p', { className: 'note', textContent: 'This folder is empty.' })]));
}

function picture(f, path) {
  const src = thumbnail(f, path, 48);
  const none = el('span', { className: 'noimg', textContent: '◻' });
  if (!src) return none;
  const img = el('img', { src, alt: '', loading: 'lazy' });
  img.onerror = () => img.replaceWith(none);
  return img;
}

const facts = f => [f.estimated_time && duration(f.estimated_time), new Date(f.modified * 1000).toLocaleDateString()].filter(Boolean).join(' · ');

async function startPrint(f, path) {
  if (!await ask('Print this file?', [f.filename, facts(f), 'Check that the bed is empty and the right materials are loaded. The printer heats up and moves.'], 'Print')) return;
  showTab('control');
  send('start', 'Starting the print', 'printer/print/start', { filename: path });
}

// ---- Camera ------------------------------------------------------------------------------------------------------

// Single pictures one after another, not the endless stream: a stream that stalls looks like a live picture, and it
// goes on while the page is not shown. Nothing is asked of the camera while it is paused or the page is out of sight.
const camera = {
  paused: false, url: null, front: $('cam-a'), back: $('cam-b'), failures: 0, timer: 0, busy: false,

  start() {
    try { this.paused = localStorage.getItem('fibreseek-camera') === 'paused'; } catch (e) { /* not kept, then */ }
    $('cam-pause').onclick = () => this.pause(!this.paused);
    document.addEventListener('visibilitychange', () => this.wake());
    this.show();
    this.wake();
  },

  pause(paused) {
    this.paused = paused;
    try { localStorage.setItem('fibreseek-camera', paused ? 'paused' : 'live'); } catch (e) { /* not kept, then */ }
    if (paused && this.busy) {
      // Drops the picture that is on its way; the one on show stays.
      this.done();
      this.back.removeAttribute('src');
    }
    this.failures = 0;
    this.show();
    this.wake();
  },

  show() {
    const button = $('cam-pause'), picture = this.front.className === 'front';
    button.textContent = this.paused ? 'Resume camera' : 'Pause camera';
    button.setAttribute('aria-pressed', this.paused);
    $('cam-paused').hidden = !this.paused;
    $('cam-off').hidden = picture;
    $('cam-off').textContent = this.paused ? 'The camera is paused' : this.failures >= 3 ? 'No camera picture' : 'Camera: waiting for a picture';
  },

  wake(delay = 0) {
    clearTimeout(this.timer);
    if (!this.paused && !document.hidden && !this.busy)
      this.timer = setTimeout(() => this.next(), delay);
  },

  done() {
    clearTimeout(this.timer);
    this.busy = false;
    this.back.onload = this.back.onerror = null;
  },

  async address() {
    let cam = {};
    try { cam = (await get('server/webcams/list')).webcams.find(c => c.snapshot_url) || {}; } catch (e) { /* the usual address below */ }
    for (const img of [this.front, this.back])
      img.style.transform = `rotate(${cam.rotation || 0}deg) scale(${cam.flip_horizontal ? -1 : 1}, ${cam.flip_vertical ? -1 : 1})`;
    // Without the slash the printer's web server answers with a redirect.
    this.url = new URL((cam.snapshot_url || '/webcam/?action=snapshot').replace(/^\/webcam\?/, '/webcam/?'), WEB);
  },

  async next() {
    this.busy = true;
    if (!this.url) {
      await this.address();
      if (this.paused || document.hidden) {
        this.busy = false;
        return this.wake();
      }
    }
    const { front, back } = this;
    back.onload = () => {
      this.done();
      this.failures = 0;
      $('camera').style.setProperty('--picture', `${back.naturalWidth} / ${back.naturalHeight}`);
      back.className = 'front';
      front.className = '';
      [this.front, this.back] = [back, front];
      this.show();
      this.wake(250);
    };
    back.onerror = () => {
      this.done();
      if (++this.failures >= 3) front.className = '';
      this.show();
      this.wake(this.failures >= 3 ? 5000 : 1000);
    };
    this.timer = setTimeout(back.onerror, 10000);
    this.url.searchParams.set('t', Date.now());
    back.src = this.url.href;
  },
};

// ---- Start -------------------------------------------------------------------------------------------------------

async function loadMaterials() {
  try {
    const [s, m] = await Promise.all(['spools', 'materials'].map(n => get(`server/files/config/${n}.json`)));
    spools = s.spools || {};
    materials = m.materials || {};
  } catch (e) { /* the feeds are shown without the material's name */ }
}

async function poll() {
  if (!document.hidden) {
    await refresh();
    render();
  }
  setTimeout(poll, S ? 1000 : 3000);
}

buildControls();
bindActions();
render();
poll();
camera.start();
loadMaterials();
