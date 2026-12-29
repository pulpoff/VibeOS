// The month in GNOME Shell's date menu, built when it is shown. GNOME gives the calendar another source of events
// whenever the session's mode changes (ui/dateMenu.js, _sessionUpdated()), and each time the calendar makes all its
// 42 days anew (ui/calendar.js, _rebuildCalendar()), and once more when the events come. On a phone that is every lock
// and every unlock, for a menu that is hidden there: the unlock's animation stood still for a tenth of a second on a
// POCO X3 NFC. Here a calendar that is not on the screen only notes that it is out of date, and is built as it comes
// on.
// calendar: a Calendar of ui/calendar.js. Returns the undo.
export function buildWhenShown(calendar) {
    const {_rebuildCalendar: rebuild, _update: update} = calendar;
    let stale = false;
    const build = () => {
        stale = false;
        rebuild.call(calendar);
        update.call(calendar);
    };
    const whenShown = method => (...args) => {
        if (calendar.mapped)
            method.apply(calendar, args);
        else
            stale = true;
    };
    calendar._rebuildCalendar = whenShown(rebuild);
    calendar._update = whenShown(update);
    const id = calendar.connect('notify::mapped', () => {
        if (calendar.mapped && stale)
            build();
    });
    return () => {
        calendar.disconnect(id);
        delete calendar._rebuildCalendar;
        delete calendar._update;
        if (stale)
            build();
    };
}
