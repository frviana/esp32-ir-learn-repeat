#pragma once

#include <Arduino.h>

const char remotePage[] PROGMEM = R"IRPAGE(
<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>IR Learn &amp; Repeat</title>
<style>
  :root { color-scheme: light; font: 16px/1.5 system-ui, sans-serif; color: #172c2a;
          background: #f3f4ef; --accent: #16564d; --border: #d0ddd6; }
  * { box-sizing: border-box; }
  body { margin: 0; }
  header { background: #173d37; color: #fff; padding: 1.35rem max(1rem, calc((100vw - 44rem)/2)); }
  h1, h2, p { margin: 0; }
  h1 { font-size: clamp(1.4rem, 5vw, 1.95rem); letter-spacing: -.035em; }
  h2 { font-size: 1.15rem; }
  main { max-width: 46rem; margin: auto; padding: 1rem; display: grid; gap: 1rem; }
  section { background: #fff; border: 1px solid var(--border); border-radius: .85rem; padding: 1rem; }
  section > * + *, form > * + * { margin-top: .75rem; }
  .row { display: flex; flex-wrap: wrap; align-items: center; gap: .6rem; }
  .row > h2 { flex: 1; }
  .fields { display: grid; grid-template-columns: repeat(auto-fit, minmax(min(100%, 12rem), 1fr)); gap: .8rem; }
  label { display: grid; gap: .3rem; font-weight: 600; }
  input, button { font: inherit; border: 1px solid var(--border); border-radius: .55rem; min-height: 2.75rem; }
  input { padding: .45rem .65rem; width: 100%; color: inherit; }
  button { padding: .4rem .8rem; background: var(--accent); border-color: var(--accent); color: #fff;
           cursor: pointer; font-weight: 650; overflow-wrap: anywhere; }
  button.secondary { background: #eef5f1; color: var(--accent); border-color: var(--border); }
  button:disabled { opacity: .48; cursor: default; }
  :focus-visible { outline: 3px solid #338675; outline-offset: 2px; }
  a { color: var(--accent); font-weight: 650; }
  .muted { color: #47605b; }
  .error { color: #9a2626; }
  #commands { padding: 0; margin-bottom: 0; list-style: none; }
  #commands li { display: grid; grid-template-columns: minmax(5rem, 8rem) 1fr auto; gap: .6rem;
                 align-items: center; padding: .7rem 0; border-top: 1px solid var(--border); }
  #commands li > div { min-width: 0; overflow-wrap: anywhere; }
  #commands small { display: block; }
  #commands .secondary { font-size: .86rem; }
  @media (max-width: 390px) { #commands li { grid-template-columns: minmax(0, 1fr) auto; }
                            #commands li > div { grid-row: 1; grid-column: 1 / -1; } }
</style>
</head>
<body>
<header><h1>IR Learn &amp; Repeat</h1></header>
<main>
  <section id="setup" hidden>
    <h2>Wi-Fi setup</h2>
    <p id="network" class="muted" aria-live="polite"></p>
    <p id="lan" hidden>Rejoin your Wi-Fi, then open <a id="lanLink"></a>.</p>
    <form id="wifi">
      <div class="fields">
        <label>Network name <input name="ssid" required maxlength="32" autocomplete="off"></label>
        <label>Password <input name="password" type="password" maxlength="64" autocomplete="off"></label>
      </div>
      <button type="submit">Join 2.4 GHz Wi-Fi</button>
    </form>
  </section>
  <section>
    <div class="row">
      <h2>Learn a command</h2>
      <button id="learn" type="button" disabled>Learn</button>
      <button id="cancel" class="secondary" type="button" hidden>Cancel</button>
    </div>
    <p id="learning" class="muted" aria-live="polite">Connecting to the ESP32…</p>
    <form id="save" hidden>
      <div class="fields">
        <label>Command name <input name="name" required maxlength="48" placeholder="TV power"></label>
        <label>Button label <input name="label" required maxlength="48" placeholder="⏻"></label>
      </div>
      <button type="submit">Save command</button>
    </form>
  </section>
  <section>
    <h2>Remote buttons</h2>
    <p id="empty" class="muted">Saved commands will appear here.</p>
    <ul id="commands" hidden></ul>
  </section>
  <p id="feedback" role="status" hidden></p>
</main>
<script>
'use strict';
const byId = id => document.getElementById(id);
const wifi = byId('wifi');
const save = byId('save');
const commands = byId('commands');
const feedback = byId('feedback');
let state;
let running = false;
let fetching = false;
let online = false;
let renderedCommands = '';
let lastCapture;
let pollTimer;

function showText(element, text) {
  if (element.textContent !== text) element.textContent = text;
}

function notify(text, error = false) {
  feedback.hidden = !text;
  feedback.classList.toggle('error', error);
  showText(feedback, text);
}

function describe(command) {
  if (command.protocol) {
    return command.protocol + ' · address ' + command.address + ' · command ' + command.command +
           ' · ' + command.bits + ' bits';
  }
  return 'Raw signal · ' + command.pulses + ' pulses · ' + command.durationUs + ' µs';
}

function renderCommands() {
  const fingerprint = JSON.stringify(state.commands);
  if (fingerprint === renderedCommands) return;
  renderedCommands = fingerprint;
  commands.replaceChildren();
  for (const command of state.commands) {
    const item = document.createElement('li');
    const play = document.createElement('button');
    play.type = 'button';
    play.textContent = command.label;
    play.setAttribute('aria-label', command.label + ': replay ' + command.name);
    play.className = 'replay';
    play.onclick = () => act('replay', {id: command.id}, 'Sent ' + command.name + '.');

    const details = document.createElement('div');
    details.textContent = command.name;
    const description = document.createElement('small');
    description.className = 'muted';
    description.textContent = describe(command);
    details.append(description);

    const remove = document.createElement('button');
    remove.type = 'button';
    remove.className = 'secondary';
    remove.textContent = 'Remove';
    remove.setAttribute('aria-label', 'Remove ' + command.name);
    remove.onclick = () => {
      if (window.confirm('Remove ' + command.name + '?')) {
        act('delete', {id: command.id}, 'Removed ' + command.name + '.');
      }
    };
    item.append(play, details, remove);
    commands.append(item);
  }
  commands.hidden = !state.commands.length;
  byId('empty').hidden = !!state.commands.length;
}

function setControls() {
  const disabled = !online || running;
  byId('learn').disabled = disabled || state?.learn === 'waiting';
  byId('cancel').disabled = disabled;
  wifi.querySelector('button').disabled = disabled || state?.joining;
  save.querySelector('button').disabled = disabled;
  for (const button of commands.querySelectorAll('button')) {
    button.disabled = disabled || (button.classList.contains('replay') && state?.learn === 'waiting');
  }
}

function render() {
  byId('setup').hidden = !state.setup;
  showText(byId('network'), state.networkMessage);
  byId('lan').hidden = !state.lanIp;
  if (state.lanIp) {
    const url = 'http://' + state.lanIp + '/';
    byId('lanLink').href = url;
    showText(byId('lanLink'), url);
  }

  const capture = state.capture;
  if (capture?.id !== lastCapture) {
    save.reset();
    lastCapture = capture?.id;
  }
  const messages = {
    idle: 'Select Learn, then press a button on the original remote.',
    waiting: 'Aim the remote at the receiver and press a key once.',
    timeout: 'No complete signal was received. Select Learn to try again.',
    rejected: state.reason
  };
  let learningMessage = messages[state.learn];
  if (capture) {
    learningMessage = describe(capture);
    if (capture.previewUs) learningMessage += ' · first pulses: ' + capture.previewUs.join(', ') + ' µs';
  }
  showText(byId('learning'), learningMessage);
  byId('cancel').hidden = state.learn !== 'waiting' && !capture;
  save.hidden = !capture;
  renderCommands();
  setControls();
}

async function request(path, fields) {
  const headers = fields ? {'X-IR-Token': state.token} : {};
  const response = await fetch('/api/' + path, {
    method: fields ? 'POST' : 'GET',
    headers,
    body: fields ? new URLSearchParams(fields) : undefined,
    cache: 'no-store',
    signal: AbortSignal.timeout(4500)
  });
  const data = await response.json();
  if (!response.ok) throw new Error(data.error || 'The request failed.');
  return data;
}

function schedulePoll() {
  clearTimeout(pollTimer);
  const active = state?.learn === 'waiting' || state?.joining;
  pollTimer = setTimeout(poll, active ? 500 : 2000);
}

async function poll() {
  if (running || fetching) return;
  fetching = true;
  try {
    state = await request('state');
    if (!online) notify('');
    online = true;
    render();
  } catch {
    online = false;
    setControls();
    notify('ESP32 unreachable. Reconnect to its hotspot or Wi-Fi and try again.', true);
  } finally {
    fetching = false;
    schedulePoll();
  }
}

async function act(path, fields = {}, success = '') {
  if (running || !online) return false;
  running = true;
  setControls();
  notify('');
  let completed = false;
  try {
    await request(path, fields);
    notify(success);
    completed = true;
  } catch (error) {
    notify(error.message || 'The request failed.', true);
  } finally {
    running = false;
    setControls();
    await poll();
  }
  return completed;
}

byId('learn').onclick = () => act('learn');
byId('cancel').onclick = () => act('cancel', {capture: state.capture?.id || '00000000'});
wifi.onsubmit = async event => {
  event.preventDefault();
  if (await act('wifi', new FormData(wifi))) wifi.elements.password.value = '';
};
save.onsubmit = event => {
  event.preventDefault();
  const fields = new FormData(save);
  fields.set('capture', state.capture?.id || '');
  act('save', fields, 'Command saved.');
};

poll();
</script>
</body>
</html>
)IRPAGE";
