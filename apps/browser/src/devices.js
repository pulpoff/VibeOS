// A page may ask which cameras and microphones there are (enumerateDevices) without using any; ads and trackers do as
// they load. WebKitGTK looks for cameras through the system's camera portal, which asks the user "Allow Browser to Use
// the Camera?" then, over the page and everything else, and the page's call waits for the answer. The standard has a
// page without permission told of one camera and one microphone, without names or ids, and nobody asked: it is told
// that here, until it has been given a camera or a microphone. Using one (getUserMedia) asks as ever.
//
// The page's own world, every frame. The functions stay WebKit's, behind a Proxy: pages look at them.
(() => {
    const proto = window.MediaDevices?.prototype;
    if (!proto?.enumerateDevices || !proto.getUserMedia)
        return;
    let given = false;
    const device = kind => {
        const values = {deviceId: '', kind, label: '', groupId: ''};
        const info = Object.create((window.InputDeviceInfo ?? window.MediaDeviceInfo).prototype);
        for (const key in values)
            Object.defineProperty(info, key, {value: values[key], enumerable: true});
        return Object.defineProperty(info, 'toJSON', {value: () => ({...values})});
    };
    proto.getUserMedia = new Proxy(proto.getUserMedia, {
        apply: (ask, self, args) => Reflect.apply(ask, self, args).then(stream => {
            given = true;
            return stream;
        }),
    });
    proto.enumerateDevices = new Proxy(proto.enumerateDevices, {
        apply: (list, self, args) => given ? Reflect.apply(list, self, args)
            : Promise.resolve([device('audioinput'), device('videoinput')]),
    });
})();
