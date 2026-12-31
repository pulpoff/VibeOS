// stops.js SECONDS: a heap like a desktop's; the longest time the main loop stands still
const {GLib, GObject, Gio} = imports.gi; const System = imports.system;
const Thing = GObject.registerClass({Signals: {hello: {}}}, class Thing extends GObject.Object { constructor(n) { super(); this.n = n; this.data = Array.from({length: 20}, (_, i) => ({i, n, s: `${n}:${i}`})); this.connect('hello', () => { this.n++; }); } });
const keep = []; for (let i = 0; i < 9000; i++) keep.push(new Thing(i));
let made = 0; const list = new Gio.ListStore();
const secs = Number(ARGV[0]); const loop = GLib.MainLoop.new(null, false); let last = GLib.get_monotonic_time(), gaps = [];
GLib.timeout_add(GLib.PRIORITY_DEFAULT, 2, () => { const t = GLib.get_monotonic_time(); gaps.push((t - last) / 1000); last = t; return true; });
GLib.timeout_add(GLib.PRIORITY_DEFAULT, 16, () => { for (let i = 0; i < 6; i++) { const x = new Thing(-1); made++; list.append(x); x.emit('hello'); if (x.n !== 0) throw new Error('signal lost'); } while (list.get_n_items() > 200) list.remove(0); const k = keep[made % keep.length]; const n = k.n; k.emit('hello'); if (k.n !== n + 1 || k.data[7].s !== `${made % keep.length}:7`) throw new Error('object broken'); return true; });
GLib.timeout_add_seconds(GLib.PRIORITY_DEFAULT, secs, () => { loop.quit(); return false; }); loop.run();
gaps.sort((a, b) => b - a); const rss = Number(new TextDecoder().decode(GLib.file_get_contents('/proc/self/statm')[1]).split(' ')[1]) * 4 / 1024;
print(`longest stops ${gaps.slice(0, 6).map(g => g.toFixed(0)).join(', ')} ms; over 12 ms: ${gaps.filter(g => g > 12).length}; made ${made}; memory ${rss.toFixed(0)} MB`);
