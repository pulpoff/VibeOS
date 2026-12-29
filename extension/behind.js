// What is behind the shade, blurred, drawn at the size the blur works at.
//
// Shell.BlurEffect in BACKGROUND mode takes the picture from the screen's own framebuffer: the windows are drawn at
// the full size, that whole framebuffer is copied, the copy is shrunk to a quarter and blurred, and the result covers
// everything drawn before. A phone's GPU draws the screen in tiles, so the copy also has every tile written out in the
// middle of the frame and read back in: on the POCO 7 ms of GPU a frame at its highest clock, and a frame has 8.3 ms
// (2026-12-29).
//
// In ACTOR mode the effect draws its actor at the quarter size in the first place. The actor here has clones of what
// is under the shade, so the blur gets the same picture, nothing is copied or read back, and while neither the windows
// nor the radius change the blur is not drawn again either. The windows themselves are not drawn: the blur covers them.
import Clutter from 'gi://Clutter';
import GObject from 'gi://GObject';
import Shell from 'gi://Shell';
import St from 'gi://St';

import * as Main from 'resource:///org/gnome/shell/ui/main.js';

export const Behind = GObject.registerClass(
class Behind extends St.Widget {
    // @over: the actor in uiGroup this is part of: what is under it there is what shows here
    constructor(over) {
        super({visible: false, clip_to_allocation: true});
        this._over = over;
        this._effect = new Shell.BlurEffect({mode: Shell.BlurMode.ACTOR, radius: 0, brightness: 1});
        this.add_effect(this._effect);
        this._layer = new St.Widget({style: 'background-color: black;'});
        this.add_child(this._layer);
        this._windows = null;           // the clone of the windows, which zooms
        this._shown = false;
        this.connect('destroy', () => this._leave());
    }

    // @radius: the blur's, 0 for none; @zoom: the windows' scale about the panel's centre
    setBlur(radius, zoom) {
        if (radius <= 0) {
            this._leave();
            return;
        }
        this._enter();
        if (this._effect.radius !== radius)
            this._effect.radius = radius;
        const {width, height} = this._over;
        this._windows?.set_scale(zoom, zoom);
        this._windows?.set_translation(width / 2 * (1 - zoom), height / 2 * (1 - zoom), 0);
    }

    _enter() {
        if (this._shown)
            return;
        this._shown = true;
        // in this mode the effect takes the actor's size as pixels, and the blur's quarter and radius from it: so this
        // one is as large as the panel in pixels, shown at the panel's size, and what it holds is scaled to it
        const {width, height} = this._over;
        const scale = global.stage.peek_stage_views()[0]?.get_scale() ?? 1;
        this.set_size(Math.round(width * scale), Math.round(height * scale));
        this.set_scale(1 / scale, 1 / scale);
        this._layer.set_size(width, height);
        this._layer.set_scale(scale, scale);
        this._fill();
        // what comes or goes under it while it shows
        Main.layoutManager.uiGroup.connectObject('child-added', () => this._fill(), 'child-removed', () => this._fill(),
            this);
        // not drawn, but not hidden: the clone draws it, its windows go on getting their frames, and the keyguard's
        // rules about what shows hold
        global.window_group.opacity = 0;
        this.show();
    }

    // clones of what is under the shade, from the bottom up, on black
    _fill() {
        const zoom = this._windows ? [this._windows.scale_x, this._windows.translation_x, this._windows.translation_y]
            : [1, 0, 0];
        this._layer.destroy_all_children();
        this._windows = null;
        for (const source of Main.layoutManager.uiGroup.get_children()) {
            if (source === this._over)
                break;
            const clone = new Clutter.Clone({source});
            if (source === global.window_group) {
                // its opacity here is the clone's own, not the group's 0; the group has no size
                this._windows = clone;
                clone.set_scale(zoom[0], zoom[0]);
                clone.set_translation(zoom[1], zoom[2], 0);
            } else {
                clone.add_constraint(new Clutter.BindConstraint({source, coordinate: Clutter.BindCoordinate.ALL}));
                for (const property of ['visible', 'opacity', 'translation-x', 'translation-y', 'scale-x', 'scale-y',
                    'pivot-point'])
                    source.bind_property(property, clone, property, GObject.BindingFlags.SYNC_CREATE);
            }
            this._layer.add_child(clone);
        }
    }

    _leave() {
        if (!this._shown)
            return;
        this._shown = false;
        Main.layoutManager.uiGroup.disconnectObject(this);
        // (the keyguard fades it in as the phone unlocks: what it has set by now is right)
        if (global.window_group.opacity === 0)
            global.window_group.opacity = 255;
        this.hide();
        this._layer.destroy_all_children();
        this._windows = null;
    }
});
