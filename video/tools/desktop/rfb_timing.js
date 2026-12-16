// Optional metadata-only timestamps for the two RFB directions. Samples
// from the separate canvas observer may be returned at the end of the run.
function startRfbTiming(url, samples, now, hostEpoch, count, report, batched) {
    const received = [], sent = [], busy = [], frames = [];
    const socket = new WebSocket(url);
    let drained = false, overflow = false;
    const record = (list, t, value, cap) => {
        if (drained || overflow) return;
        if (list.length >= cap) {
            overflow = true;
            report('error timing overflow');
        } else {
            list.push([t, value]);
        }
    };
    socket.addEventListener('message', e => {
        record(received, now(), e.data.byteLength, 20000);
    });
    const send = socket.send.bind(socket);
    socket.send = bytes => {
        record(sent, now(), bytes.byteLength, 20000);
        send(bytes);
    };
    const longTasks = PerformanceObserver.supportedEntryTypes.includes('longtask');
    if (longTasks) {
        new PerformanceObserver(list => {
            for (const item of list.getEntries()) {
                record(busy, Math.round(item.startTime * 1000 + hostEpoch),
                       Math.round(item.duration * 1000), 4000);
            }
        }).observe({type:'longtask'});
    }
    samples.addEventListener('message', async e => {
        if (e.data !== 'finish' || drained || overflow) return;
        drained = true;
        for (const bytes of frames) {
            while (samples.bufferedAmount > 1000000) {
                if (samples.readyState !== WebSocket.OPEN) throw new Error('sample stream closed');
                await new Promise(r => setTimeout(r, 8));
            }
            samples.send(bytes);
        }
        frames.length = 0;
        samples.send(JSON.stringify({received, sent, busy, longTasks, shown:count(), batched, overflow}));
    });
    return {
        socket,
        get stopped() { return drained || overflow; },
        submit(bytes) {
            if (!batched) {
                samples.send(bytes);
            } else if (frames.length >= 2000) {
                overflow = true;
                report('error pending samples overflow');
            } else {
                frames.push(bytes);
            }
        },
    };
}

