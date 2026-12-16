"""Loopback-only display comparison for one isolated lab VNC socket.
Use the project's unmodified noVNC module. No input events or browser profile reuse.
"""
import argparse, asyncio, contextlib, json, os, signal, tempfile, time
from pathlib import Path
from aiohttp import web, WSMsgType

def us():
    return time.monotonic_ns()//1000

async def run(args):
    d=args.out.resolve()
    d.mkdir(exist_ok=False,parents=True)
    stop=asyncio.Event()
    for sig in (signal.SIGINT,signal.SIGTERM):
        asyncio.get_running_loop().add_signal_handler(sig,stop.set)
    active=set()
    app=web.Application()
    route=web.RouteTableDef()
    @route.get('/')
    async def index(req):
        return web.FileResponse(Path(__file__).with_name('canvas.html'))
    @route.get('/clock')
    async def clock(req):
        return web.Response(text=str(us()))
    @route.post('/status')
    async def status(req):
        text=await req.text()
        with (d/'client.log').open('a') as f:
            print(us(),text[:512],file=f)
        if text.startswith('connected '):
            (d/'ready').write_text(text)
        return web.Response(text='ok')
    @route.get('/samples')
    async def samples(req):
        if req.headers.get('Origin')!=origin or 'samples' in active:
            raise web.HTTPForbidden()
        active.add('samples')
        stream=web.WebSocketResponse(max_msg_size=40000)
        await stream.prepare(req)
        with (d/'desktop-web.bin').open('xb') as out:
            async for msg in stream:
                if msg.type!=WSMsgType.BINARY or len(msg.data)!=36904:
                    raise ValueError('bad sample')
                out.write(msg.data)
        return stream
    @route.get('/display')
    async def display(req):
        if req.headers.get('Origin')!=origin or 'display' in active:
            raise web.HTTPForbidden()
        active.add('display')
        stream=web.WebSocketResponse(protocols=('binary',),compress=False)
        await stream.prepare(req)
        reader,writer=await asyncio.open_unix_connection(args.socket)
        async def outgoing():
            with (d/'wire.csv').open('x') as log:
                print('start_us,end_us,bytes',file=log)
                while data:=await reader.read(262144):
                    t=us()
                    await stream.send_bytes(data)
                    print(t,us(),len(data),sep=',',file=log)
        async def incoming():
            async for msg in stream:
                if msg.type!=WSMsgType.BINARY:
                    break
                writer.write(msg.data)
                await writer.drain()
        jobs=[asyncio.create_task(fn()) for fn in (incoming,outgoing)]
        try:
            await asyncio.wait(jobs,return_when=asyncio.FIRST_COMPLETED)
        finally:
            for task in jobs:task.cancel()
            await asyncio.gather(*jobs,return_exceptions=True)
            writer.close()
        return stream
    app.add_routes(route)
    app.router.add_static('/novnc/',args.novnc)
    runner=web.AppRunner(app,access_log=None,shutdown_timeout=2)
    await runner.setup()
    site=web.TCPSite(runner,'127.0.0.1',0)
    await site.start()
    origin='http://127.0.0.1:'+str(runner.addresses[0][1])
    with tempfile.TemporaryDirectory(prefix='evq-frontend-',ignore_cleanup_errors=True) as profile, (d/'chrome.log').open('w') as log:
        proc=await asyncio.create_subprocess_exec(args.browser,'--headless=new','--disable-background-networking',
            '--no-first-run','--no-default-browser-check','--disable-sync','--window-size=1280,960',
            '--user-data-dir='+profile,origin,stdout=log,stderr=log)
        try:
            for _ in range(200):
                if proc.returncode is not None:raise RuntimeError('browser exited')
                if (d/'ready').exists():break
                await asyncio.sleep(.1)
            else:raise RuntimeError('noVNC did not connect')
            with contextlib.suppress(asyncio.TimeoutError):
                await asyncio.wait_for(stop.wait(),args.seconds)
        finally:
            if proc.returncode is None:
                proc.terminate()
                await proc.wait()
            await runner.cleanup()

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('socket',type=Path)
    p.add_argument('novnc',type=Path)
    p.add_argument('out',type=Path)
    p.add_argument('--browser',default='google-chrome')
    p.add_argument('--seconds',type=int,default=100)
    asyncio.run(run(p.parse_args()))

