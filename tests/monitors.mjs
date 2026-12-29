import assert from 'node:assert/strict';

// Exercise the bundled noVNC decoder, viewport and coordinate conversion
// without opening a socket. Only the DOM and raster drawing are stubbed.
let size = {width: 390, height: 791};
function element() {
    return {
        style: {}, width: 0, height: 0,
        appendChild(el) { el.parentNode = this; }, removeChild() {}, scrollTo() {},
        getBoundingClientRect() { return size; },
        getContext() { return {drawImage() {}, getImageData() {}, putImageData() {}}; },
    };
}
globalThis.window = {isSecureContext: true, addEventListener() {}};
globalThis.document = {documentElement: {}, body: element(), createElement: element};
globalThis.MutationObserver = globalThis.ResizeObserver = class {};
const {default: MonitorViewer} = await import('./monitors.js');
class Offline extends MonitorViewer {
    _connect() {}
}
const rfb = new Offline(element(), 'offline');
const display = rfb._display;
const first = {x: 0, y: 180, w: 1280, h: 720};
const second = {x: 1280, y: 0, w: 600, h: 900};
const all = {x: 0, y: 0, w: 1880, h: 900};
function update(...screens) {
    const data = Buffer.alloc(4 + 16 * screens.length);
    data[0] = screens.length;
    screens.forEach(({x, y, w, h}, i) => {
        data.writeUInt32BE(i, 4 + 16 * i);
        [x, y, w, h].forEach((value, j) => data.writeUInt16BE(value, 8 + 16 * i + 2 * j));
    });
    rfb._FBU = {x: 0, y: 0, width: all.w, height: all.h};
    const sock = rfb._sock;
    sock._rQ = data;
    sock._rQi = 0;
    for (let n = 0; n <= data.length; ++n) {
        sock._rQlen = n;
        assert.equal(rfb._handleExtendedDesktopSize(), n === data.length);
        assert.equal(sock._rQi, n < data.length ? 0 : data.length);
    }
}
rfb.scaleViewport = true;
update(first, second);
assert.deepEqual(rfb.monitors, [first, second]);
assert.deepEqual(display._viewportLoc, all);
rfb.select(rfb.monitors[1]);
assert.deepEqual(display._viewportLoc, second);
assert.equal(display.absX(195), 1580);
assert.equal(display.absY(195), 300);
update(first, second);
assert.deepEqual(display._viewportLoc, second);

// At actual size, pan to both extremes and rotate the phone.
rfb.scaleViewport = false;
rfb.clipViewport = true;
display.viewportChangePos(5000, 5000);
assert.deepEqual(display._viewportLoc, {x: 1490, y: 109, w: 390, h: 791});
display.viewportChangePos(-5000, -5000);
assert.deepEqual(display._viewportLoc, {x: 1280, y: 0, w: 390, h: 791});
size = {width: 791, height: 390};
rfb._updateClip();
assert.deepEqual(display._viewportLoc, {x: 1280, y: 0, w: 600, h: 390});
rfb.select(rfb.monitors[0]);
display.viewportChangePos(5000, 5000);
assert.deepEqual(display._viewportLoc, {x: 489, y: 510, w: 791, h: 390});
rfb.scaleViewport = true;
rfb.clipViewport = false;
assert.deepEqual(display._viewportLoc, first);
rfb.select(null);
assert.deepEqual(display._viewportLoc, all);
rfb.select(rfb.monitors[1]);
update(first, {...second, w: 601}); // invalid bounds, fall back to the full view
assert.deepEqual(rfb.monitors, []);
assert.deepEqual(display._viewportLoc, all);
update(first, second);
rfb.select(rfb.monitors[0]);
update(all);
assert.deepEqual(rfb.monitors, []);
assert.deepEqual(display._viewportLoc, all);
