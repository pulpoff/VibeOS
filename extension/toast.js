// Android's toast: a short line at the bottom of the screen, over everything, for a moment (Toast.LENGTH_LONG). The
// quick settings tell with it of a switch that could not change (qs.js: "Bluetooth couldn't turn on"), the tile back
// at the system's state. One at a time: a new one takes the place of the one shown. It takes no touch.
import Clutter from 'gi://Clutter';
import GLib from 'gi://GLib';
import Pango from 'gi://Pango';
import St from 'gi://St';

import * as Main from 'resource:///org/gnome/shell/ui/main.js';

import {Color, cogl, font, rgba, themed} from './palette.js';
import {overWindows} from './scanout.js';
import {dp} from './units.js';

const SHOWN_MS = 3500;                  // Toast.LENGTH_LONG
const FADE_MS = 150;
// AOSP's text_toast.xml and toast_frame, dp: 16 to the sides and 12 above and below the words (14 sp), at least 48
// tall, its corners 28; over the gesture bar, as a toast's window keeps clear of it
const PAD_X = 16;
const PAD_Y = 12;
const MIN_H = 48;
const RADIUS = 28;
const MAX_W = 360;
const SIDE_MARGIN = 24;
const FROM_BOTTOM = 64;

export class Toast {
    constructor() {
        this._hideId = 0;
        this.actor = new St.Widget({name: 'vibeosToast', reactive: false, visible: false, opacity: 0});
        this._text = new Clutter.Text({font_name: font(14, 400), line_wrap: true,
            line_wrap_mode: Pango.WrapMode.WORD_CHAR, line_alignment: Pango.Alignment.CENTER});
        this.actor.add_child(this._text);
        themed(this.actor, () => {
            this.actor.style = `background-color: ${rgba(Color.surfaceContainerHighest, 1)}; ` +
                `border-radius: ${dp(RADIUS).toFixed(2)}px;`;
            this._text.color = cogl(Color.onSurface);
        });
        // over the shade and the windows; not reactive, so a touch on it goes to what is under it
        Main.layoutManager.addTopChrome(this.actor);
        overWindows(this.actor);
    }

    get text() {
        return this.actor.visible ? this._text.text : null;
    }

    show(text) {
        this._text.text = text;
        this._layout();
        // over what came to the top since (a heads-up)
        this.actor.get_parent()?.set_child_above_sibling(this.actor, null);
        this.actor.show();
        this.actor.remove_transition('opacity');
        this.actor.ease({opacity: 255, duration: FADE_MS, mode: Clutter.AnimationMode.EASE_OUT_QUAD});
        if (this._hideId)
            GLib.source_remove(this._hideId);
        this._hideId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, SHOWN_MS, () => {
            this._hideId = 0;
            this.actor.ease({opacity: 0, duration: FADE_MS, mode: Clutter.AnimationMode.EASE_IN_QUAD,
                onComplete: () => this.actor.hide()});
            return GLib.SOURCE_REMOVE;
        });
    }

    _layout() {
        const monitor = Main.layoutManager.primaryMonitor;
        if (!monitor)
            return;
        const maxText = Math.min(dp(MAX_W), monitor.width - 2 * dp(SIDE_MARGIN)) - 2 * dp(PAD_X);
        this._text.width = -1;
        const [, natural] = this._text.get_preferred_width(-1);
        const textW = Math.min(Math.ceil(natural), Math.floor(maxText));
        this._text.width = textW;
        const [, textH] = this._text.get_preferred_height(textW);
        const w = textW + 2 * dp(PAD_X);
        const h = Math.max(dp(MIN_H), textH + 2 * dp(PAD_Y));
        this._text.set_position(Math.round(dp(PAD_X)), Math.round((h - textH) / 2));
        this.actor.set_size(Math.round(w), Math.round(h));
        this.actor.set_position(Math.round(monitor.x + (monitor.width - w) / 2),
            Math.round(monitor.y + monitor.height - dp(FROM_BOTTOM) - h));
    }

    destroy() {
        if (this._hideId)
            GLib.source_remove(this._hideId);
        this._hideId = 0;
        this.actor.destroy();
    }
}
