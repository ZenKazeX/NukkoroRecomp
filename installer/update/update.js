// Shadow the Hedgehog: Check for updates, in the setup's look. Step 1 asks GitHub (through Update.ps1 -Check) whether a
// newer version is out and shows its notes; step 2 downloads and verifies its setup (Update.ps1 -Download), then
// starts it (Update.ps1 -Run) with this install folder chosen, and closes this window so the setup can replace it.
'use strict';

// ---- native bridge (as the setup's) ----------------------------------------------------------
const native = (() => {
  const view = window.chrome && window.chrome.webview;
  let nextId = 0;
  const pending = new Map();
  const listeners = [];
  if (view) view.addEventListener('message', ({ data }) => {
    if (data && Number.isInteger(data.id) && pending.has(data.id)) {
      const { resolve, reject } = pending.get(data.id);
      pending.delete(data.id);
      if (data.error) reject(new Error(data.error)); else resolve(data);
    } else if (data && data.type) listeners.forEach(fn => fn(data));
  });
  return {
    available: !!view,
    request(command, payload = '') {
      if (!view) return Promise.reject(new Error('This page must run inside the update program.'));
      return new Promise((resolve, reject) => {
        const id = ++nextId;
        pending.set(id, { resolve, reject });
        view.postMessage(`${command}|${id}|${payload}`);
      });
    },
    send(message) { if (view) view.postMessage(message); },
    on(fn) { listeners.push(fn); },
  };
})();

// ---- state -------------------------------------------------------------------------------------
const state = {
  phase: 'checking',   // checking | checked | downloading | starting | started | failed
  check: null,         // Update.ps1 -Check: { ok, state: newer|current|ahead|error, installed, latest, notes, page, message, size, verifiable, blocker }
  progress: 0, error: '', target: '',
};
const $ = selector => document.querySelector(selector);
const content = $('#content'), back = $('#back'), next = $('#next');
const escapeText = value => String(value ?? '').replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
const size = bytes => bytes >= 1024 ** 2 ? `${Math.round(bytes / 1024 ** 2)} MB` : bytes > 0 ? `${Math.max(1, Math.round(bytes / 1024))} KB` : '';
const newer = () => !!(state.check && state.check.ok && state.check.state === 'newer');

// ---- art and layout (as the setup's) ------------------------------------------------------------
function loadArt(present) {
  document.querySelectorAll('[data-art]').forEach(img => {
    if (!present) { img.classList.add('missing'); img.remove(); return; }
    img.addEventListener('error', () => { img.classList.add('missing'); }, { once: true });
    if (img.id === 'art-logo') img.addEventListener('load', () => document.body.classList.add('has-logo'), { once: true });
    img.src = `https://art.nukkoro.local/${img.dataset.art}`;
  });
}
function fit() {
  const width = window.innerWidth, height = window.innerHeight;
  const scale = Math.min(width / 1265, height / 648);
  const ox = (width - 1265 * scale) / 2, oy = (height - 648 * scale) / 2;
  $('#stage').style.transform = `translate(${ox}px, ${oy}px) scale(${scale})`;
  const edge = ox + 216 * scale;
  $('#bg-sidebar').style.width = `${edge}px`;
  $('#bg-main').style.left = `${edge}px`;
  const view = { left: -ox / scale, top: -oy / scale, right: (width - ox) / scale, bottom: (height - oy) / scale };
  const clip = (id, area) => {
    const el = document.getElementById(id);
    if (!el) return;
    const x = el.offsetLeft, y = el.offsetTop, w = el.offsetWidth, h = el.offsetHeight;
    el.style.clipPath = `inset(${Math.max(0, area.top - y)}px ${Math.max(0, x + w - area.right)}px ${Math.max(0, y + h - area.bottom)}px ${Math.max(0, area.left - x)}px)`;
  };
  const main = { ...view, left: Math.max(216, view.left) };
  const sidebar = { ...view, right: 215 };
  clip('art-dooms-eye', main);
  clip('art-shadow', main);
  // The sidebar has two steps: Eggman shows from just below them.
  clip('art-eggman', { ...sidebar, top: 140, bottom: 462 });
  clip('art-commander', sidebar);
}

// ---- the check ----------------------------------------------------------------------------------
async function runCheck() {
  Object.assign(state, { phase: 'checking', check: null, error: '', progress: 0 });
  render();
  try {
    const reply = await native.request('update-check');
    state.check = reply.result;
  } catch (e) { state.check = { ok: false, state: 'error', message: e.message }; }
  state.phase = 'checked';
  render();
}

// ---- pages ----------------------------------------------------------------------------------------
function renderChecking() {
  content.innerHTML = `<h1>Check for Updates</h1>
    <p class="description">Asking GitHub for the newest version of the game...</p>
    <div class="progress-details"><span id="operation"><span class="spinner" aria-hidden="true"></span><span>Checking</span></span></div>`;
}
function renderChecked() {
  const c = state.check || {};
  if (!c.ok) {
    content.innerHTML = `<h1>Could Not Check</h1>
      <div class="card caution"><strong>${escapeText(c.message || 'Something went wrong.')}</strong></div>
      <p class="hint">Nothing was changed. The game works as before.</p>`;
    return;
  }
  if (c.state !== 'newer') {
    content.innerHTML = `<h1>No Update Needed</h1>
      <p class="description">${escapeText(c.message)}</p>
      <p class="hint">Updates are only ever looked for when you check here.</p>`;
    return;
  }
  const notes = c.notes ? `<div class="notes-title">What's new in version ${escapeText(c.latest)}</div><div class="notes">${escapeText(c.notes)}</div>` : '';
  const page = c.page ? ` <a class="link" id="release-page">See the release page</a>` : '';
  const blocker = c.blocker
    ? `<div class="card caution"><strong>${escapeText(c.blocker)}</strong> <a class="link" id="recheck">Check again</a></div>` : '';
  const unverified = c.verifiable ? ''
    : `<div class="card caution"><strong>This file cannot be verified.</strong> GitHub gives no checksum for it, so the update cannot make sure it arrives exactly as published. Update only if you trust this release.</div>`;
  content.innerHTML = `<h1>Update Available</h1>
    <p class="description">${escapeText(c.message)}${page}</p>
    <div class="versions">You have: <span>${escapeText(c.installed || 'an unknown version')}</span> &nbsp; Newest: <span>${escapeText(c.latest)}</span></div>
    ${notes}${blocker}${unverified}
    <p class="hint">Update downloads the new setup${c.size ? ` (${size(c.size)})` : ''} and opens it with this game folder chosen. Your saves, settings and mods are kept.</p>`;
  const recheck = $('#recheck');
  if (recheck) recheck.addEventListener('click', runCheck);
  const link = $('#release-page');
  if (link) link.addEventListener('click', () => native.request('open-url', c.page).catch(() => {}));
}
function renderProgress() {
  const titles = { downloading: 'Downloading...', starting: 'Starting the Setup', started: 'Starting the Setup', failed: 'Update Failed' };
  const c = state.check || {};
  const descriptions = {
    downloading: `Downloading the setup of version ${escapeText(c.latest)} from GitHub.`,
    starting: 'The download is complete. Starting the setup...',
    started: 'The setup of the new version is opening. Confirm the update there; this window closes now.',
    failed: `${escapeText(state.error)}`,
  };
  const percent = Math.round(state.progress * 100);
  const page = $('#progress-page');
  if (page && page.dataset.phase === state.phase) {
    $('#progress-page .progress-fill').style.width = `${percent}%`;
    $('#percent').textContent = `${percent}%`;
    return;
  }
  const busy = state.phase === 'downloading' || state.phase === 'starting';
  content.innerHTML = `<div id="progress-page" data-phase="${state.phase}">
    <h1>${titles[state.phase]}</h1>
    <p class="description">${descriptions[state.phase]}</p>
    ${state.phase === 'failed' ? '<p class="hint">Nothing was changed. The game works as before.</p>' : `
    <div class="progress-track" role="progressbar" aria-valuemin="0" aria-valuemax="100" aria-valuenow="${percent}"><div class="progress-fill" style="width:${percent}%"></div></div>
    <div class="progress-details"><span id="operation">${busy ? '<span class="spinner" aria-hidden="true"></span>' : ''}<span>${state.phase === 'downloading' ? 'Downloading' : 'Verified and ready'}</span></span><span class="progress-right"><span id="percent">${percent}%</span></span></div>`}
    </div>`;
}
function render() {
  const step = state.phase === 'checking' || state.phase === 'checked' ? 1 : 2;
  document.querySelectorAll('.step').forEach(button => {
    if (Number(button.dataset.step) === step) button.setAttribute('aria-current', 'step'); else button.removeAttribute('aria-current');
  });
  if (state.phase === 'checking') renderChecking();
  else if (state.phase === 'checked') renderChecked();
  else renderProgress();
  updateButtons();
}
function updateButtons() {
  const busy = state.phase === 'checking' || state.phase === 'downloading' || state.phase === 'starting' || state.phase === 'started';
  back.textContent = 'Close';
  back.disabled = state.phase === 'starting' || state.phase === 'started';
  if (newer() && state.phase === 'checked') {
    next.textContent = state.check.verifiable ? 'Update' : 'Update anyway';
    next.disabled = !!state.check.blocker;
  } else {
    next.textContent = state.phase === 'failed' && state.downloaded ? 'Try again' : 'Check again';
    next.disabled = busy;
  }
}

// ---- the update ------------------------------------------------------------------------------------
async function startDownload() {
  const c = state.check;
  if (!c.verifiable) {
    const answer = await showDialog('Update without verifying?',
      'GitHub gives no checksum for this setup file, so it cannot be verified. Update anyway?',
      [{ label: 'Cancel', value: false }, { label: 'Update anyway', value: true }]);
    if (!answer) return;
  }
  Object.assign(state, { phase: 'downloading', progress: 0, error: '', downloaded: false });
  render();
  try { await native.request('update-download', c.verifiable ? 'verified' : 'unverified'); }
  catch (e) { state.phase = 'failed'; state.error = e.message; render(); }
}
async function startSetup() {
  state.phase = 'starting';
  render();
  let reply = null;
  try { reply = (await native.request('update-run')).result; } catch (e) { reply = { ok: false, message: e.message }; }
  if (reply && reply.ok) {
    state.phase = 'started';
    render();
    // This window goes, so the setup can replace the files it runs from.
    setTimeout(() => native.send('close'), 2500);
  } else {
    state.phase = 'failed';
    state.error = (reply && reply.message) || 'The setup could not be started.';
    render();
  }
}
let downloadError = '';
native.on(message => {
  if (message.type === 'update') {
    const e = message.event || {};
    if (e.type === 'progress') { state.progress = Math.max(state.progress, e.value); render(); }
    else if (e.type === 'error') downloadError = e.message;
    else if (e.type === 'done') { state.progress = 1; state.downloaded = true; }
  } else if (message.type === 'update-exit') {
    if (message.code === 0 && state.downloaded) { startSetup(); return; }
    state.phase = 'failed';
    state.error = downloadError || `The download stopped (code ${message.code}).`;
    downloadError = '';
    render();
  }
});

// ---- dialogs (as the setup's) ---------------------------------------------------------------------
function showDialog(title, text, buttons) {
  return new Promise(resolve => {
    const modal = $('#modal');
    modal.innerHTML = `<section class="dialog" role="dialog" aria-modal="true"><h2>${escapeText(title)}</h2><p>${escapeText(text)}</p><div class="actions">` +
      buttons.map((b, i) => `<button class="button" data-index="${i}">${escapeText(b.label)}</button>`).join('') + '</div></section>';
    modal.hidden = false;
    modal.querySelectorAll('button').forEach(button => button.addEventListener('click', () => {
      modal.hidden = true; modal.innerHTML = '';
      resolve(buttons[Number(button.dataset.index)].value);
    }));
    modal.querySelector('button:first-child').focus();
  });
}
// Called by the host when the window's close button is pressed: a running download is stopped (nothing is changed).
window.requestClose = async () => {
  if (state.phase === 'downloading') {
    const answer = await showDialog('Stop the download?', 'Nothing has been changed yet.',
      [{ label: 'Keep downloading', value: false }, { label: 'Stop', value: true }]);
    if (!answer) return;
  }
  native.send('close');
};

// ---- wiring ----------------------------------------------------------------------------------------
back.addEventListener('click', () => window.requestClose());
next.addEventListener('click', () => {
  if (newer() && state.phase === 'checked') startDownload();
  else if (state.phase === 'failed' && state.downloaded) startSetup();
  else runCheck();
});
window.addEventListener('resize', fit);

// ---- start -------------------------------------------------------------------------------------------
(async () => {
  fit();
  let info = { art: false };
  try { info = await native.request('ping'); } catch { /* opened outside the program */ }
  state.target = info.target || '';
  loadArt(info.art);
  fit();
  if (native.available) runCheck();
  else { state.phase = 'checked'; state.check = { ok: false, message: 'Open this page with "Check for updates" in the Start menu.' }; render(); }
})();
