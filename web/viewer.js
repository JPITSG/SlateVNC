import MonitorViewer from './monitors.js';

const $ = id => document.getElementById(id);
const secure = location.protocol === 'https:';
const host = location.host;
const password = $('password');
let viewer, started, timer, observer, timeout;
let allowControl = false, allowClipboard = false, connected = false;

function action(id, icon, title) {
    $(id).querySelector('use').setAttribute('href', '#' + icon);
    $(id).title = title;
    $(id).setAttribute('aria-label', title);
}
function report(text = '', error = false) {
    $('message').textContent = text;
    $('message').className = error ? '' : 'info';
}
function mask(hidden = true) {
    password.type = hidden ? 'password' : 'text';
    action('reveal', hidden ? 'eye' : 'hidden', hidden ? 'Show password' : 'Hide password');
}
function busy(value) {
    for (const id of ['connect', 'password', 'watch', 'scale', 'reveal']) $(id).disabled = value;
    $('connect').querySelector('span').textContent = value ? 'Connecting…' : 'Connect';
}
$('host').textContent = $('remote').textContent = host;
$('protocol').querySelector('span').textContent = secure ? 'HTTPS' : 'HTTP';
if (!secure) {
    $('protocol').classList.add('open');
    $('protocol').querySelector('use').setAttribute('href', '#unlock');
}
$('notice').textContent = secure ? 'This connection uses TLS encryption.' :
    'Unencrypted HTTP. Use a trusted network or tunnel.';
$('theme').onclick = () => {
    const light = document.documentElement.classList.toggle('light');
    action('theme', light ? 'moon' : 'sun', light ? 'Switch to dark mode' : 'Switch to light mode');
};
$('reveal').onclick = () => mask(password.type !== 'password');
window.addEventListener('blur', () => mask());
$('helpButton').onclick = () => $('helpDialog').showModal();
for (const button of document.querySelectorAll('[data-close]'))
    button.onclick = () => button.closest('dialog').close();
for (const dialog of document.querySelectorAll('dialog'))
    dialog.onclose = () => { if (connected) viewer.focus(); };

function setWatch(watch) {
    viewer.viewOnly = watch || !allowControl;
    $('control').disabled = !allowControl;
    $('control').setAttribute('aria-pressed', viewer.viewOnly);
    $('control').querySelector('span').textContent = viewer.viewOnly ? 'View only' : 'Control';
    action('control', viewer.viewOnly ? 'eye' : 'monitor', !allowControl ? 'View only on the sharing PC' :
        viewer.viewOnly ? 'Enable remote control' : 'Switch to view only');
    $('keys').disabled = viewer.viewOnly;
    $('clipboard').disabled = viewer.viewOnly || !allowClipboard;
    $('clipboard').title = !allowClipboard ? 'Clipboard disabled on the sharing PC' :
        viewer.viewOnly ? 'Clipboard disabled in view only' : 'Text clipboard';
}
function setFit(fit) {
    // With no scaling, touch users can pan the clipped desktop by dragging.
    const pan = !fit && matchMedia('(pointer: coarse)').matches;
    viewer.scaleViewport = fit;
    viewer.clipViewport = pan;
    viewer.dragViewport = pan;
    $('resize').setAttribute('aria-pressed', fit);
    action('resize', 'fit', fit ? 'Show actual size' : 'Fit to window');
}
const picker = $('displayPicker'), displayDialog = $('displayDialog');
const resolution = ({w, h}) => w + ' × ' + h;
function measure() {
    if (connected) $('size').textContent = resolution(viewer.viewSize);
}
function updatePicker() {
    if (displayDialog.open) displayDialog.close();
    const index = viewer.monitors.indexOf(viewer.selected) + 1;
    picker.hidden = !viewer.monitors.length;
    picker.dataset.number = index || '';
    const label = index ? 'Display ' + index : 'All displays';
    picker.querySelector('span').textContent = label;
    action('displayPicker', index ? 'monitor' : 'displays', 'Choose display · ' + label);
    measure();
}
picker.onclick = () => {
    const map = $('arrangement'), list = $('displayList');
    map.replaceChildren();
    list.replaceChildren();
    const {w, h} = viewer.desktopSize;
    const scale = Math.min(244 / w, 94 / h);
    map.style.width = w * scale + 'px';
    map.style.height = h * scale + 'px';
    for (const [i, screen] of [null, ...viewer.monitors].entries()) {
        const label = screen ? 'Display ' + i : 'All displays';
        const choose = () => {
            viewer.select(screen);
            updatePicker();
        };
        const current = screen === viewer.selected;
        const row = $('displayOption').content.firstElementChild.cloneNode(true);
        row.querySelector('span').textContent = label;
        row.querySelector('small').textContent = resolution(screen ?? {w, h});
        row.setAttribute('aria-pressed', current);
        row.onclick = choose;
        list.append(row);
        if (!screen) continue;
        const tile = document.createElement('button');
        tile.title = label;
        tile.setAttribute('aria-label', label);
        tile.tabIndex = -1; // The same choices are keyboard accessible in the list.
        tile.setAttribute('aria-pressed', current || !viewer.selected);
        tile.style.left = screen.x * scale + 'px';
        tile.style.top = screen.y * scale + 'px';
        tile.style.width = screen.w * scale + 'px';
        tile.style.height = screen.h * scale + 'px';
        if (Math.min(screen.w, screen.h) * scale >= 24) tile.textContent = i;
        tile.onclick = choose;
        map.append(tile);
    }
    const bounds = picker.getBoundingClientRect();
    displayDialog.style.setProperty('--anchor', (bounds.left + bounds.right) / 2 + 'px');
    displayDialog.showModal();
    list.querySelector('[aria-pressed=true]').focus();
};
displayDialog.onclick = event => {
    const box = displayDialog.getBoundingClientRect();
    if (event.clientX < box.left || event.clientX > box.right ||
        event.clientY < box.top || event.clientY > box.bottom) displayDialog.close();
};
function updateTime() {
    const elapsed = Math.floor((Date.now() - started) / 1000);
    $('timer').textContent = [Math.floor(elapsed / 3600), Math.floor(elapsed / 60) % 60, elapsed % 60]
        .map(n => String(n).padStart(2, '0')).join(':');
}
function showSession() {
    clearTimeout(timeout);
    connected = true;
    $('welcome').hidden = true;
    $('session').hidden = false;
    document.title = host + ' · Slate VNC';
    setWatch($('watch').checked);
    setFit($('scale').checked);
    const canvas = $('screen').querySelector('canvas');
    observer = new MutationObserver(measure);
    observer.observe(canvas, {attributes: true, attributeFilter: ['width', 'height']});
    updatePicker();
    started = Date.now();
    updateTime();
    timer = setInterval(updateTime, 1000);
    viewer.focus();
}
function reset(text, error) {
    clearInterval(timer);
    clearTimeout(timeout);
    observer?.disconnect();
    viewer = undefined;
    connected = allowControl = allowClipboard = false;
    for (const dialog of document.querySelectorAll('dialog[open]')) dialog.close();
    if (document.fullscreenElement) document.exitFullscreen().catch(() => {});
    for (const field of ['received', 'outgoing', 'typing', 'password']) $(field).value = '';
    $('clipMessage').textContent = '';
    $('screen').replaceChildren();
    $('session').hidden = true;
    $('welcome').hidden = false;
    document.title = 'Slate VNC · Web viewer';
    busy(false);
    report(text, error);
    password.focus({preventScroll: true});
}
function disconnect() {
    const current = viewer;
    reset('Disconnected. Enter the password to reconnect.');
    current?.disconnect();
}
$('login').onsubmit = event => {
    event.preventDefault();
    if (viewer) return;
    if (!/^[ -~]{8}$/.test(password.value)) {
        report('Use exactly eight printable ASCII characters.', true);
        return;
    }
    const credentials = {password: password.value};
    password.value = '';
    mask();
    busy(true);
    report();
    const url = (secure ? 'wss://' : 'ws://') + host + '/socket';
    let failed = false;
    try {
        const session = new MonitorViewer($('screen'), url, {credentials, shared: true});
        viewer = session;
        session.background = '#0c0d12';
        session.viewOnly = true;
        session.addEventListener('monitorschange', () => {
            if (viewer === session) updatePicker();
        });
        session.addEventListener('desktopname', event => {
            if (viewer !== session) return;
            const policy = event.detail.name.split(' / ');
            allowControl = policy.includes('control');
            allowClipboard = policy.includes('clipboard');
        });
        session.addEventListener('securityfailure', () => { failed = true; });
        session.addEventListener('connect', () => {
            delete credentials.password;
            if (viewer === session) showSession();
        });
        session.addEventListener('clipboard', event => {
            if (viewer === session && !session.viewOnly && allowClipboard)
                $('received').value = event.detail.text;
        });
        session.addEventListener('disconnect', () => {
            delete credentials.password;
            if (viewer !== session) return;
            reset(failed ? 'Password rejected. Check the VNC password and try again.' :
                connected ? 'The session ended. Enter the password to reconnect.' :
                'Could not connect. Check the server or wait a minute and try again.', !connected);
        });
        timeout = setTimeout(() => {
            if (viewer !== session) return;
            reset('Connection timed out. Check that sharing is available.', true);
            session.disconnect();
        }, 30000);
    } catch {
        reset('Could not start the viewer. Try a current browser with HTTPS.', true);
    }
};
$('connect').disabled = false;
$('disconnect').onclick = disconnect;
window.addEventListener('pagehide', () => { if (viewer) disconnect(); });
$('resize').onclick = () => { setFit(!viewer.scaleViewport); viewer.focus(); };
$('control').onclick = () => { setWatch(!viewer.viewOnly); viewer.focus(); };
$('fullscreen').hidden = !document.fullscreenEnabled;
$('fullscreen').onclick = async () => {
    if (document.fullscreenElement) await document.exitFullscreen();
    else await document.documentElement.requestFullscreen();
    viewer?.focus();
};
document.addEventListener('fullscreenchange', () => {
    const full = !!document.fullscreenElement;
    action('fullscreen', full ? 'exit' : 'full', full ? 'Exit full screen' : 'Full screen');
});
$('snapshot').onclick = () => {
    const download = document.createElement('a');
    viewer.toBlob(blob => {
        if (!blob) return;
        const url = URL.createObjectURL(blob);
        download.href = url;
        download.download = 'Slate-VNC-' + new Date().toISOString().replaceAll(':', '-') + '.png';
        download.click();
        setTimeout(() => URL.revokeObjectURL(url), 10000);
    }, 'image/png');
    viewer.focus();
};
$('keys').onclick = () => $('keysDialog').showModal();
const keys = {
    tab: [0xff09, 'Tab'], escape: [0xff1b, 'Escape'], enter: [0xff0d, 'Enter'],
    windows: [0xffeb, 'MetaLeft'], backspace: [0xff08, 'Backspace'],
};
for (const button of document.querySelectorAll('[data-keys]')) {
    button.onclick = () => {
        const name = button.dataset.keys;
        if (name === 'secure') viewer.sendCtrlAltDel();
        else if (name === 'switch') {
            viewer.sendKey(0xffe9, 'AltLeft', true);
            viewer.sendKey(...keys.tab);
            viewer.sendKey(0xffe9, 'AltLeft', false);
        } else viewer.sendKey(...keys[name]);
        $('keysDialog').close();
    };
}
$('typing').oninput = event => {
    if (event.isComposing) return;
    for (const c of $('typing').value) {
        const point = c.codePointAt(0);
        viewer.sendKey(point < 256 ? point : 0x1000000 | point, 'Unidentified');
    }
    $('typing').value = '';
};
$('typing').onkeydown = event => {
    if (event.key === 'Enter' || event.key === 'Backspace') {
        event.preventDefault();
        viewer.sendKey(...keys[event.key.toLowerCase()]);
    }
};
$('clipboard').onclick = () => {
    $('clipMessage').textContent = '';
    $('clipDialog').showModal();
};
$('copy').onclick = async () => {
    const field = $('received');
    field.select();
    if (!field.value) return;
    try {
        await navigator.clipboard.writeText(field.value);
        $('clipMessage').textContent = 'Copied.';
    } catch {
        $('clipMessage').textContent = 'Use Copy on the selected text.';
    }
};
$('send').onclick = () => {
    const text = $('outgoing').value;
    if (!text || viewer.viewOnly || !allowClipboard) return;
    if (/[^\x00-\xff]/.test(text)) {
        $('clipMessage').textContent = 'The VNC clipboard supports Latin-1 text only.';
        return;
    }
    viewer.clipboardPasteFrom(text);
    $('outgoing').value = '';
    $('clipMessage').textContent = 'Sent to the PC.';
};
