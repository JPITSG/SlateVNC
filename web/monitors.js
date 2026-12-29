import RFB from '@novnc/novnc';

// Keep the integration with the pinned noVNC version here. Its RFB client
// consumes ExtendedDesktopSize but exposes only the overall desktop. Peek at
// the standard screen records without changing the decoder's read position.
function monitors(bytes, width, height) {
    const data = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    const screens = [];
    for (let i = 0; i < bytes[0]; i++) {
        const offset = 8 + 16 * i; // count + padding, then skip the screen ID
        const x = data.getUint16(offset), y = data.getUint16(offset + 2);
        const w = data.getUint16(offset + 4), h = data.getUint16(offset + 6);
        if (!w || !h || x + w > width || y + h > height) return [];
        screens.push({x, y, w, h});
    }
    return screens.length > 1 ? screens : [];
}

export default class MonitorViewer extends RFB {
    monitors = [];
    selected = null;

    constructor(...args) {
        super(...args);
        // noVNC handles touch drags by moving the viewport. Bound those moves
        // to the chosen screen, including after a phone rotation.
        const display = this._display;
        const move = display.viewportChangePos.bind(display);
        display.viewportChangePos = (dx, dy) => {
            const m = this.selected;
            if (m) {
                const v = display._viewportLoc;
                dx = Math.max(m.x - v.x, Math.min(dx, m.x + m.w - v.w - v.x));
                dy = Math.max(m.y - v.y, Math.min(dy, m.y + m.h - v.h - v.y));
            }
            move(dx, dy);
        };
    }

    _handleExtendedDesktopSize() {
        if (this._sock.rQwait('Screen count', 1)) return false;
        const size = 4 + this._sock.rQpeek8() * 16;
        if (this._sock.rQwait('Screen layout', size)) return false;
        const {x, y, width, height} = this._FBU;
        if (x === 1 && y !== 0) return super._handleExtendedDesktopSize(); // resize denied
        const next = monitors(this._sock.rQpeekBytes(size, false), width, height);
        const changed = JSON.stringify(next) !== JSON.stringify(this.monitors);
        if (changed) {
            this.selected = null;
            this.monitors = next;
        }
        const done = super._handleExtendedDesktopSize();
        if (changed) {
            this.select(null);
            this.dispatchEvent(new Event('monitorschange'));
        }
        return done;
    }

    // Only clip the presentation canvas. Keep decoding the entire framebuffer
    // so CopyRect, pointer coordinates and switching back work without a refresh.
    _updateClip() {
        const m = this.selected;
        if (!m) return super._updateClip();
        const display = this._display;
        if (!display.clipViewport) display.clipViewport = true;
        const size = this.clipViewport && !this.scaleViewport ? this._screenSize() : m;
        display.viewportChangeSize(Math.min(size.w, m.w), Math.min(size.h, m.h));
        this._setClippingViewport(true);
    }

    select(monitor) {
        this.selected = monitor;
        this._updateClip();
        const {x, y} = this._display._viewportLoc;
        this._display.viewportChangePos((monitor?.x ?? 0) - x, (monitor?.y ?? 0) - y);
        this._updateScale();
        this._screen.scrollTo(0, 0);
    }

    get desktopSize() {
        return {w: this._display.width, h: this._display.height};
    }

    get viewSize() {
        return this.selected ?? this.desktopSize;
    }

    toBlob(callback, type, quality) {
        const m = this.selected;
        if (!m) return super.toBlob(callback, type, quality);
        // A panned phone viewport may show only part of the selected monitor.
        const canvas = document.createElement('canvas');
        canvas.width = m.w;
        canvas.height = m.h;
        canvas.getContext('2d').drawImage(this._display._backbuffer, -m.x, -m.y);
        canvas.toBlob(callback, type, quality);
    }
}
