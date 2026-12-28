#!/bin/sh
# power-menu.sh SOURCE_DIR: the power menu's items and what they ask of logind (powermenu.js), driven by power-menu.js
# on a copy whose GNOME Shell imports, logind and the modules it draws with are stand-ins (written here), and whose
# restarts.js reads the test's own files for /etc/vibeos/android and /etc/vibeos/recovery: which items there are
# (Restart to recovery only with its file and never while the lock screen is up), Restart to recovery's question
# before anything is asked, Cancel asking nothing, Restart asking logind for the recovery's reboot parameter and the
# restart under the end cover. GLib is real; nothing draws, no bus.
set -eu
src=$(cd "$1" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
t=$(mktemp -d)
trap 'rm -rf "${t:?}"' EXIT
mkdir "$t/etc"
cp "$here/power-menu.js" "$t/"
sed -E -e "s#'gi://(Gio|Shell|St)'#'./gi-\1.js'#" \
    -e "s#'resource:///org/gnome/shell/ui/main.js'#'./main.js'#" "$src/powermenu.js" > "$t/powermenu.js"
grep -q "from './gi-Gio.js'" "$t/powermenu.js" && grep -q "from './main.js'" "$t/powermenu.js" ||
	{ echo "power-menu.sh: powermenu.js's imports not replaced" >&2; exit 1; }
sed -e "s#'/etc/vibeos/#'$t/etc/#" "$src/restarts.js" > "$t/restarts.js"
grep -q "'$t/etc/recovery'" "$t/restarts.js" || { echo "power-menu.sh: restarts.js's paths not replaced" >&2; exit 1; }
cat > "$t/stand-ins.js" <<'EOF'
// What powermenu.js takes from GNOME Shell and from the modules it draws with: actors that keep their children,
// properties and signal handlers, the modal stack, a monitor; logind on the system bus and pkexec, recorded; the end
// cover and the alert dialog, recorded, their answers given by the test
export const state = {modal: [], calls: [], dialogs: [], covers: [], helpers: []};

class Actor {
    constructor(props = {}) {
        this.children = [];
        this.parent = null;
        this.destroyed = false;
        this.visible = true;
        this.handlers = {};
        Object.assign(this, props);
    }

    connect(signal, handler) {
        (this.handlers[signal] ??= []).push(handler);
        return 1;
    }

    emit(signal, ...args) {
        for (const h of this.handlers[signal] ?? [])
            h(this, ...args);
    }

    add_child(child) {
        child.parent = this;
        this.children.push(child);
    }

    set_child(child) {
        this.add_child(child);
    }

    destroy_all_children() {
        for (const child of [...this.children])
            child.destroy();
    }

    destroy() {
        this.destroy_all_children();
        if (this.parent)
            this.parent.children.splice(this.parent.children.indexOf(this), 1);
        this.parent = null;
        this.destroyed = true;
    }

    show() {
        this.visible = true;
    }

    hide() {
        this.visible = false;
    }

    set_position(x, y) {
        this.x = x;
        this.y = y;
    }

    set_size(width, height) {
        this.width = width;
        this.height = height;
    }

    set_pivot_point() {}

    set_scale() {}
}

export const St = {Widget: Actor, Button: Actor, ButtonMask: {PRIMARY: 1}};
export const Shell = {ActionMode: {NONE: 0, SYSTEM_MODAL: 4}};

export const Main = {
    pushModal(actor, params) {
        const grab = {actor, params};
        state.modal.push(grab);
        return grab;
    },
    popModal(grab) {
        state.modal.splice(state.modal.indexOf(grab), 1);
    },
    layoutManager: {primaryMonitor: {x: 0, y: 0, width: 360, height: 760}},
};

// logind: each call's method and parameters, in order; refuse makes the next one fail as logind's no would
export const Gio = {
    _promisify() {},
    DBusCallFlags: {NONE: 0},
    SubprocessFlags: {NONE: 0},
    DBus: {
        system: {
            call(name, path, iface, method, params) {
                state.calls.push([iface, method, params.deepUnpack()]);
                if (state.refuse) {
                    state.refuse = false;
                    return Promise.reject(new Error('Access denied'));
                }
                return Promise.resolve(null);
            },
        },
    },
    Subprocess: {
        new(argv) {
            state.helpers.push(argv);
            return {wait_async: () => Promise.resolve(), get_if_exited: () => true, get_exit_status: () => 0};
        },
    },
};
Gio.DBusConnection = {prototype: {}};
Gio.Subprocess.prototype = {};

export class EndCover {
    constructor() {
        this.showing = false;
    }

    end(ask) {
        this.showing = true;
        state.covers.push(ask);
    }

    destroy() {}
}

export class Dialog {
    constructor(question, done) {
        this.question = question;
        this._done = done;
        this.shown = false;
        this.closed = false;
        state.dialogs.push(this);
    }

    show() {
        this.shown = true;
    }

    // a button: its answer, then the dialog goes
    answer(value) {
        const done = this._done;
        this._done = null;
        done?.(value);
        this.close();
    }

    close() {
        this.destroy();
    }

    destroy() {
        this.closed = true;
        const done = this._done;
        this._done = null;
        done?.(null);
    }
}

// keyguard.js's Keyguard: showing, 'changed' as it changes; connectObject as GNOME Shell's signal tracker has it
export class Keyguard {
    constructor() {
        this.showing = false;
        this._handlers = new Map();
    }

    get connections() {
        return this._handlers.size;
    }

    connectObject(signal, handler, owner) {
        this._handlers.set(owner, handler);
    }

    disconnectObject(owner) {
        this._handlers.delete(owner);
    }

    set(showing) {
        this.showing = showing;
        for (const h of [...this._handlers.values()])
            h();
    }
}

export class AndroidText extends Actor {
    constructor(text, sizeSp, wght, params) {
        super({text, sizeSp, wght, params});
        this.textWidth = text.length * 20 * sizeSp / 14;
        this.textHeight = 40;
        this.inset = 0;
    }
}

export class VectorIcon extends Actor {
    constructor(name, size, colour) {
        super({name, size, colour});
    }
}
EOF
for m in Gio Shell St; do
	printf "import {%s as m} from './stand-ins.js';\nexport default m;\n" "$m" > "$t/gi-$m.js"
done
printf "import {Main} from './stand-ins.js';\nexport const {layoutManager, pushModal, popModal} = Main;\n" > "$t/main.js"
printf "export {EndCover} from './stand-ins.js';\n" > "$t/endcover.js"
printf "export {Dialog} from './stand-ins.js';\n" > "$t/pairdialog.js"
printf "export {VectorIcon} from './stand-ins.js';\n" > "$t/icons.js"
printf "export {AndroidText} from './stand-ins.js';\n" > "$t/text.js"
printf "export const _ = s => s;\n" > "$t/l10n.js"
cat > "$t/motion.js" <<'EOF'
// at once: the last frame, then done
export const LINEAR = p => p;
export const bezier = () => p => p;
export function animate(actor, {to, onUpdate, onDone}) {
    onUpdate?.(to);
    onDone?.();
    return {stop() {}};
}
EOF
printf "export const Color = {};\nexport const cogl = () => null;\nexport const rgba = () => 'black';\nexport const themed = (actor, f) => f();\n" > "$t/palette.js"
printf "export class PowerMenuSkin {}\n" > "$t/powermenuskin.js"
printf "export const skinOf = () => null;\n" > "$t/qsskin.js"
printf "export const shadeLook = () => 'material';\nexport const watchShadeLook = () => () => {};\n" > "$t/shellthemes.js"
printf "export const WIDTH = 1080, HEIGHT = 2280;\nexport const px = v => v / 3;\n" > "$t/units.js"
gjs -m "$t/power-menu.js" "$t"
