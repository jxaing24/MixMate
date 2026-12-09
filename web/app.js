const $ = id => document.getElementById(id);
let port, reader, readingTask, closing = false, connected = false, ready = false;
let pump = 1, zeroed = false, busy = '', requestPending = false, startRequested = false;
let writeQueue = Promise.resolve(), pollTimer, responseTimer, lastActivity = 0;
let target = 45, lastMl = 0;
let connectionIssue = '';
let mode = 'recipes', recipeId = 'latte', selectedPlan = RECIPES[0].amounts.slice();
let drinkName = 'Latte-style', activePump = 0, completedPumps = [];
function plan() {
  if (mode === 'recipes') return RECIPES.find(r => r.id === recipeId).amounts.slice();
  const amounts = [0, 0, 0]; amounts[pump - 1] = Number($('amount').value); return amounts;
}
function stepView() {
  $('recipe-steps').hidden = mode === 'sensors';
  $('recipe-steps').innerHTML = POUR_ORDER.map(id => { const i = id - 1, ml = selectedPlan[i]; return ml > 0 ?
    `<li class="${completedPumps.includes(i + 1) ? 'done' : activePump === i + 1 ? 'active' : ''}"><strong>${INGREDIENTS[i]}</strong>${ml} mL · ${completedPumps.includes(i + 1) ? 'Done' : activePump === i + 1 ? 'Pouring' : 'Waiting'}</li>` : ''; }).join('');
}

const encoder = new TextEncoder();
function notice(text, error = false) { $('notice').textContent = text; $('notice').classList.toggle('error', error); }
function render() {
  const volume = Number($('amount').value);
  const valid = mode !== 'custom' || (Number.isInteger(volume) && volume >= 5 && volume <= 500);
  const recipe = RECIPES.find(r => r.id === recipeId);
  $('connection').textContent = ready ? 'Connected via USB' : connected ? (connectionIssue || 'Checking firmware…') : 'Disconnected';
  $('connect').textContent = connected ? 'Disconnect' : 'Connect micro:bit';
  $('recipe-panel').hidden = mode !== 'recipes';
  $('custom-panel').hidden = mode !== 'custom';
  $('sensor-panel').hidden = mode !== 'sensors';
  $('bowl-controls').hidden = false;
  $('progress').hidden = mode === 'sensors';
  $('start').disabled = !ready || !!busy || !valid || (mode !== 'sensors' && !zeroed);
  $('start').textContent = mode === 'sensors' ? 'Enable sensors' : busy === 'pouring' ? 'Making your drink…' :
    mode === 'recipes' ? `Make ${recipe.name} · ${recipe.amounts.reduce((a, b) => a + b, 0)} mL` : `Pour ${valid ? volume : '—'} mL ${INGREDIENTS[pump - 1].toLowerCase()}`;
  $('stop').hidden = !busy || busy === 'zeroing';
  $('stop').disabled = busy === 'stopping';
  $('stop').textContent = mode === 'sensors' ? 'Disable sensors' : 'Stop pouring';
  $('tare').disabled = !ready || !!busy;
  $('tare').textContent = busy === 'zeroing' ? 'Zeroing…' : 'Zero bowl';
  $('amount').disabled = !!busy;
  document.querySelectorAll('.mode').forEach(b => { b.disabled = !!busy; b.classList.toggle('selected', b.dataset.mode === mode); b.setAttribute('aria-pressed', b.dataset.mode === mode); });
  document.querySelectorAll('.recipe').forEach(b => { b.disabled = !!busy; b.classList.toggle('selected', b.dataset.recipe === recipeId); b.setAttribute('aria-pressed', b.dataset.recipe === recipeId); });
  document.querySelectorAll('.pump').forEach(b => { b.disabled = !!busy; b.classList.toggle('selected', Number(b.dataset.pump) === pump); b.setAttribute('aria-pressed', Number(b.dataset.pump) === pump); });
  $('help').textContent = !ready ? 'Connect your micro:bit to get started.' : mode === 'sensors' ?
    (busy ? 'Align one pair to pour. Button B or Disable sensors stops control.' : 'Power the sensors and aim all three emitters away before enabling.') :
    busy === 'zeroing' ? 'Keep the empty cup still.' : busy ? 'Leave the cup in place through every ingredient.' :
    !zeroed ? 'Zero your empty cup before making a drink.' : !valid ? 'Enter a whole number from 5 to 500 mL.' : 'Cup zeroed. Ready to pour.';
  stepView();
}
function progress(ml, goal) {
  lastMl = Math.max(0, ml);
  const pct = Math.min(100, Math.max(0, 100 * ml / goal));
  $('poured').textContent = lastMl.toFixed(1);
  $('percent').textContent = `${Math.round(pct)}%`;
  $('progress').value = pct;
  $('liquid').style.height = `${pct * 0.88}%`;
  $('progress-label').textContent = `${lastMl.toFixed(1)} of ${goal} mL`;
}
async function send(command) {
  writeQueue = writeQueue.catch(() => {}).then(async () => {
    if (!port?.writable) throw new Error('USB connection is closed.');
    const writer = port.writable.getWriter();
    try { await writer.write(encoder.encode(command + '\n')); } finally { writer.releaseLock(); }
  });
  return writeQueue;
}
function serialFailure(error) {
  notice(error.message || 'Connection lost. Reconnect the micro:bit.', true);
  void disconnect();
}
function handle(message) {
  lastActivity = Date.now();
  if (!message || typeof message.event !== 'string') return;
  if (message.event === 'ready') {
    clearTimeout(responseTimer);
    if (message.version !== 6) {
      ready = false; connectionIssue = 'Firmware update required';
      notice('The board has older firmware. Flash the included mixmate_web firmware, then reconnect.', true);
      render(); return;
    }
    connectionIssue = '';
    ready = true; zeroed = false; busy = ''; startRequested = false; requestPending = false; notice('Connected. Put an empty cup on the tray and zero the scale, or choose Sensors.');
  } else if (message.event === 'weight') {
    requestPending = false;
    if (Number.isFinite(message.grams)) {
      $('weight').textContent = message.grams.toFixed(1);
      if (busy === 'manual') $('poured').textContent = message.grams.toFixed(1);
    }
  } else if (message.event === 'tared') {
    requestPending = false; busy = ''; zeroed = true; $('weight').textContent = '0.0';
    $('stage').textContent = 'Ready to pour'; notice('Bowl zeroed. Choose your amount and start pouring.');
  } else if (message.event === 'confirm') {
    if (startRequested && busy === 'starting' && message.target === target && Array.isArray(message.amounts) && message.amounts.length === 3 && message.amounts.every((ml, i) => ml === selectedPlan[i])) {
      startRequested = false; void send('Y').catch(serialFailure);
    } else { void send('X').catch(serialFailure); }
  } else if (message.event === 'started') {
    busy = 'pouring'; $('stage').textContent = 'Pouring'; notice(`Making ${drinkName}. Ingredients pour one at a time.`);
  } else if (message.event === 'step_started') {
    activePump = message.pump;
    $('stage').textContent = `Pouring ${INGREDIENTS[activePump - 1].toLowerCase()}`;
    notice(`${INGREDIENTS[activePump - 1]} · ${message.step_target} mL. The next ingredient starts automatically.`);
  } else if (message.event === 'step_complete') {
    if (!completedPumps.includes(message.pump)) completedPumps.push(message.pump);
    progress(message.ml, target);
  } else if (message.event === 'progress') {
    if (Number.isFinite(message.ml) && Number.isFinite(message.grams)) {
      progress(message.ml, target); $('weight').textContent = message.grams.toFixed(1);
    }
  } else if (message.event === 'complete') {
    busy = ''; activePump = 0; $('stage').textContent = 'Drink ready'; zeroed = false;
    if (Number.isFinite(message.ml)) progress(message.ml, target);
    notice(`${drinkName} is ready · ${lastMl.toFixed(1)} mL measured. Empty and zero the cup for the next drink.`);
  } else if (message.event === 'manual_ready') {
    busy = 'manual'; zeroed = false; $('stage').textContent = 'Sensors enabled';
    $('poured').textContent = $('weight').textContent; $('pour-unit').textContent = 'g on scale';
    $('progress-label').textContent = 'Live weight · align one beam pair to pour'; $('percent').textContent = '';
    $('progress').value = 0; $('liquid').style.height = '0%';
    notice('Sensors enabled. Aim a pair together to start its ingredient.');
  } else if (message.event === 'manual_scale_unavailable') {
    $('weight').textContent = '—'; $('poured').textContent = '—';
    notice('Scale unavailable. Check its connection, then disable and re-enable sensors to retry. Beam control is still enabled.', true);
  } else if (message.event === 'manual_status') {
    for (let i = 0; i < 3; i++) {
      const aligned = !!(message.aligned & (1 << i));
      $('beam-' + i).textContent = aligned ? 'Aligned' : 'Ready';
      $('beam-' + i).classList.toggle('active', aligned);
    }
    if (message.aligned && (message.aligned & (message.aligned - 1)))
      notice('Multiple pairs are aligned. Point all emitters away before trying one pair.');
  } else if (message.event === 'manual_pump') {
    $('stage').textContent = message.on ? `Pouring ${INGREDIENTS[message.pump - 1].toLowerCase()}` : 'Sensors enabled';
    notice(message.on ? `${INGREDIENTS[message.pump - 1]} is running. Aim away to stop; 3-second limit.` : 'Pump stopped. Point all pairs away before pouring again.');
  } else if (message.event === 'manual_exit') {
    busy = ''; zeroed = false; $('stage').textContent = 'Sensors disabled';
    notice('Sensor control stopped. You can choose a recipe or enable sensors again.');
  } else if (message.event === 'stopped') {
    startRequested = false; busy = ''; zeroed = false; requestPending = false;
    $('stage').textContent = 'Stopped'; notice('Pumps stopped. Empty and zero the bowl before another pour.');
  } else if (message.event === 'error') {
    startRequested = false; requestPending = false;
    if (busy) { busy = ''; zeroed = false; $('stage').textContent = 'Check the bowl'; }
    notice(message.message || 'Check the device and try again.', true);
  } else if (message.event === 'idle' && busy === 'stopping') {
    busy = ''; zeroed = false;
  }
  render();
}
async function readLoop() {
  const decoder = new TextDecoder();
  let buffer = '';
  reader = port.readable.getReader();
  try {
    while (true) {
      const {value, done} = await reader.read();
      if (done) break;
      buffer += decoder.decode(value, {stream: true});
      let end;
      while ((end = buffer.indexOf('\n')) >= 0) {
        const line = buffer.slice(0, end).trim(); buffer = buffer.slice(end + 1);
        // Boot bytes may precede the first record after opening the USB port.
        const marker = line.indexOf('@{');
        if (marker >= 0) {
          let message;
          try { message = JSON.parse(line.slice(marker + 1)); }
          catch { continue; }
          handle(message);
        }
      }
      if (buffer.length > 8192) buffer = '';
    }
  } catch (error) { if (!closing) notice('USB connection lost. Reconnect to continue.', true); }
  finally { reader.releaseLock(); reader = null; if (!closing) setTimeout(() => void disconnect(), 0); }
}
async function disconnect() {
  if (closing) return;
  closing = true; clearInterval(pollTimer); clearTimeout(responseTimer);
  if (busy) { try { await send('X'); } catch {} }
  if (reader) { try { await reader.cancel(); } catch {} }
  if (readingTask) { try { await readingTask; } catch {} }
  try { await writeQueue; } catch {}
  if (port) { try { await port.close(); } catch {} }
  port = null; readingTask = null; connected = ready = zeroed = false;
  busy = ''; requestPending = startRequested = false; $('weight').textContent = '—';
  render(); closing = false;
}
$('connect').onclick = async () => {
  if (connected) { await disconnect(); notice('Disconnected. Connect again when you are ready.'); return; }
  if (!('serial' in navigator)) { notice('Open this page in desktop Chrome or Edge to connect over USB.', true); return; }
  $('connect').disabled = true;
  try {
    port = await navigator.serial.requestPort({filters: [{usbVendorId: 0x0d28}]});
    await port.open({baudRate: 38400});
    connected = true; ready = false; connectionIssue = ''; lastActivity = Date.now(); render();
    readingTask = readLoop();
    await send('HELLO');
    responseTimer = setTimeout(() => { if (!ready && !connectionIssue) { connectionIssue = 'No response'; notice('No firmware response. Load MixMate Web firmware, or press Reset on the micro:bit.', true); render(); } }, 8000);
    pollTimer = setInterval(() => {
      if (!ready && !connectionIssue) void send('HELLO').catch(serialFailure);
      if (ready && !busy && !requestPending) {
        requestPending = true; void send('W').catch(serialFailure);
      }
      if (ready && Date.now() - lastActivity > 15000) {
        if (busy) void send('X').catch(() => {});
        requestPending = false; startRequested = false; busy = ''; zeroed = false;
        notice('Device stopped responding. Reconnect before pouring again.', true);
        ready = false; connectionIssue = 'Connection lost'; render();
      }
    }, 1100);
  } catch (error) {
    await disconnect();
    if (error.name !== 'NotFoundError') notice('Could not connect. Close miniterm and try again. ' + error.message, true);
  } finally { $('connect').disabled = false; }
};
$('tare').onclick = () => { busy = 'zeroing'; requestPending = false; render(); void send('T').catch(serialFailure); };
$('amount').oninput = () => { if (mode === 'custom') selectedPlan = plan(); render(); };
document.querySelectorAll('.pump').forEach(b => b.onclick = () => { pump = Number(b.dataset.pump); selectedPlan = plan(); render(); });
document.querySelectorAll('.recipe').forEach(b => b.onclick = () => { recipeId = b.dataset.recipe; selectedPlan = plan(); activePump = 0; completedPumps = []; render(); });
document.querySelectorAll('.mode').forEach(b => b.onclick = () => {
  mode = b.dataset.mode; selectedPlan = plan(); activePump = 0; completedPumps = [];
  $('pour-unit').textContent = 'mL poured'; render();
});
$('start').onclick = () => {
  if ($('start').disabled) return;
  if (mode === 'sensors') {
    busy = 'arming'; render(); notice('Learning the three apart levels. Keep emitters pointed away.');
    void send('M').catch(serialFailure);
    return;
  }
  selectedPlan = plan(); target = selectedPlan.reduce((a, b) => a + b, 0);
  drinkName = mode === 'recipes' ? RECIPES.find(r => r.id === recipeId).name : INGREDIENTS[pump - 1];
  busy = 'starting'; startRequested = true; activePump = 0; completedPumps = [];
  $('pour-unit').textContent = 'mL poured';
  progress(0, target); $('stage').textContent = 'Starting'; notice('Checking the cup before pouring…'); render();
  void send(`R ${selectedPlan.join(' ')}`).catch(serialFailure);
};
$('stop').onclick = () => { busy = 'stopping'; startRequested = false; $('stage').textContent = 'Stopping'; render(); void send('X').catch(serialFailure); };
navigator.serial?.addEventListener('disconnect', () => { notice('Micro:bit disconnected. Reconnect to continue.', true); void disconnect(); });
render();
