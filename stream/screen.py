"""screen.py : asks (the desktop's own dialog) which monitor to show, writes it as raw I420 1280x720 at FPS to stdout. The choice is remembered in screen.token; NEW=1 asks again."""
import os,sys,time,threading,gi,dbus
from dbus.mainloop.glib import DBusGMainLoop
gi.require_version('Gst','1.0'); gi.require_version('GstApp','1.0'); from gi.repository import GLib,Gst,GstApp
# 1280 x 720: see avatar-stream.
FPS=float(os.environ.get('FPS','30')); W,H=1280,720; TOK=os.path.expanduser('~/.config/avatar-stream-screen'); log=lambda *a:print(*a,file=sys.stderr,flush=True)
DBusGMainLoop(set_as_default=True); Gst.init(None); bus=dbus.SessionBus(); P='org.freedesktop.portal.ScreenCast'; obj=bus.get_object('org.freedesktop.portal.Desktop','/org/freedesktop/portal/desktop'); sc=dbus.Interface(obj,P); me=bus.get_unique_name()[1:].replace('.','_'); n=[0]; loop=GLib.MainLoop(); last=[None]
def ask(call,then,**o):
    n[0]+=1; t='avatar%d'%n[0]; o=dbus.Dictionary(o,signature='sv'); o['handle_token']=t
    # The answer comes as a signal on a path made of our name and the token, so the listener has to be there before the question is asked.
    def got(code,res):
        if code: log('screen sharing was not allowed (code %d)'%code); os._exit(3)
        then(res)
    bus.add_signal_receiver(got,'Response','org.freedesktop.portal.Request',path='/org/freedesktop/portal/desktop/request/%s/%s'%(me,t)); call(o)
def created(r):
    # 1 = whole monitors, 2 = with the mouse pointer drawn in, 2 = remember until the user takes it back [xdg-desktop-portal, ScreenCast].
    s=r['session_handle']; o=dict(types=dbus.UInt32(1),cursor_mode=dbus.UInt32(2),persist_mode=dbus.UInt32(2))
    if os.path.exists(TOK) and not os.environ.get('NEW'): o['restore_token']=open(TOK).read()
    ask(lambda q:sc.SelectSources(s,q),lambda _:ask(lambda q:sc.Start(s,'',q),lambda r:started(s,r)),**o)
def started(s,r):
    # Remembering the choice is a permission, so nobody else may read it.
    if 'restore_token' in r: open(TOK,'w').write(str(r['restore_token'])); os.chmod(TOK,0o600)
    node=int(r['streams'][0][0]); log('monitor',dict(r['streams'][0][1]).get('size')); fd=sc.OpenPipeWireRemote(s,dbus.Dictionary({},signature='sv')).take()
    # One picture in the queue, and an old one is dropped: a monitor gives more pictures than are sent.
    p=Gst.parse_launch(f'pipewiresrc fd={fd} path={node} do-timestamp=true ! queue max-size-buffers=1 leaky=downstream ! videoconvertscale add-borders=true n-threads=2 ! video/x-raw,format=I420,width={W},height={H},pixel-aspect-ratio=1/1 ! appsink name=a emit-signals=true max-buffers=1 drop=true sync=false')
    def new(a):
        b=a.emit('pull-sample').get_buffer(); last[0]=b.extract_dup(0,b.get_size()); return Gst.FlowReturn.OK
    p.get_by_name('a').connect('new-sample',new); bs=p.get_bus(); bs.add_signal_watch(); bs.connect('message::error',lambda b,m:(log('capture:',m.parse_error()[0].message),os._exit(4))); p.set_state(Gst.State.PLAYING); globals()['keep']=p; threading.Thread(target=out,daemon=True).start()
def out():
    while last[0] is None: time.sleep(.01)
    assert len(last[0])==W*H*3//2,len(last[0]); t=time.monotonic(); k=0
    try:
        while True:
            d=memoryview(last[0])
            while len(d): d=d[os.write(1,d):]
            # Written at a steady beat even if nothing on the screen changes: the desktop sends no picture then, but the encoder needs one.
            k+=1; w=t+k/FPS-time.monotonic(); time.sleep(w) if w>0 else None
    except BrokenPipeError: os._exit(0)
ask(lambda q:sc.CreateSession(q),created,session_handle_token='avatar'); loop.run()
