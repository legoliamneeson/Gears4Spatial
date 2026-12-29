"""Experimental Gears 4 UWP 14.4.0.2 launcher and 7.1.4 feasibility test."""
import argparse
import ctypes as C
from ctypes import wintypes as W
import datetime
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import time
import uuid
import frida
from process_lifetime import GameExitGuard,GameExited,bounded_call,clean_exit

ROOT=Path(__file__).resolve().parent
DLL_SHA256='12db12a874ef82170db2ee9b302e0b23e73ddb15a9ee0c7c099343d61a26d824'
guard=None

class GUID(C.Structure):
    _fields_=[('data',C.c_ubyte*16)]
    def __init__(self,value):super().__init__();self.data[:]=uuid.UUID(value).bytes_le

def activate(aumid):
    ole=C.OleDLL('ole32');ole.CoInitializeEx(None,0)
    ole.CoCreateInstance.argtypes=[C.POINTER(GUID),C.c_void_p,W.DWORD,C.POINTER(GUID),C.POINTER(C.c_void_p)]
    obj=C.c_void_p()
    hr=ole.CoCreateInstance(C.byref(GUID('45BA127D-10A8-46EA-8AB7-56EA9078943C')),None,1,
                            C.byref(GUID('2e941141-7f97-4756-ba1d-9decde894a3d')),C.byref(obj))
    if hr<0:raise RuntimeError(f'Windows activation failed: 0x{hr&0xffffffff:08x}')
    vt=C.cast(obj,C.POINTER(C.POINTER(C.c_void_p))).contents
    try:
        pid=W.DWORD()
        function=C.WINFUNCTYPE(C.c_long,C.c_void_p,W.LPCWSTR,W.LPCWSTR,W.DWORD,C.POINTER(W.DWORD))(vt[3])
        hr=function(obj,aumid,None,0,C.byref(pid))
        if hr<0:raise RuntimeError(f'Gears could not start: 0x{hr&0xffffffff:08x}')
        return pid.value
    finally:
        C.WINFUNCTYPE(C.c_ulong,C.c_void_p)(vt[2])(obj)
        ole.CoUninitialize()

def package_info():
    command=("$p=Get-AppxPackage -Name 'Microsoft.SpartaUWP'; "
             "if(-not $p){throw 'Gears of War 4 is not installed for this user.'}; "
             "$m=Get-AppxPackageManifest -Package $p.PackageFullName; "
             "$a=@($m.Package.Applications.Application)|Where-Object {$_.Id -match 'Gear'}|Select-Object -First 1; "
             "@{version=$p.Version.ToString();aumid=($p.PackageFamilyName+'!'+$a.Id)}|ConvertTo-Json -Compress")
    result=subprocess.run([str(Path(os.environ['WINDIR'])/'System32/WindowsPowerShell/v1.0/powershell.exe'),
                           '-NoProfile','-NonInteractive','-Command',command],capture_output=True,text=True,
                          timeout=20,creationflags=subprocess.CREATE_NO_WINDOW)
    if result.returncode:raise RuntimeError('Gears 4 package lookup failed: '+result.stderr.strip())
    info=json.loads(result.stdout)
    if info['version']!='14.4.0.2':raise RuntimeError('This prototype supports only Gears 4 UWP version 14.4.0.2.')
    return info

AGENT=r'''
const main=Process.mainModule;
const nt=main.base.add(main.base.add(0x3c).readU32());
if(main.name.toLowerCase()!=='geargame.exe'||nt.add(8).readU32()!==0x5d155372||nt.add(24+56).readU32()!==0xab7cc00)
  throw new Error('Unsupported Gears 4 build');
if(Process.enumerateModules().some(m=>/easyanticheat|battleye/i.test(m.name)))throw new Error('Protected session unsupported');
let dll=null,stop=null,heartbeat=null,getStatus=null;
const status=()=>JSON.parse(getStatus().readUtf8String());
rpc.exports={
  readiness(){
    if(!main.base.add(0x9103530).readPointer().isNull())return 'too_late';
    const prefix=Array.from(new Uint8Array(main.base.add(0x4f35390).readByteArray(11))).map(x=>x.toString(16).padStart(2,'0')).join('');
    return prefix==='405355574881ec80000000'?'ready':'waiting';
  },
  arm(path){
    dll=Module.load(path);
    const arm=new NativeFunction(dll.getExportByName('BridgeArm'),'int',[]);
    stop=new NativeFunction(dll.getExportByName('BridgeStop'),'int',[]);
    heartbeat=new NativeFunction(dll.getExportByName('BridgeHeartbeat'),'int',[]);
    getStatus=new NativeFunction(dll.getExportByName('BridgeStatus'),'pointer',[]);
    const hr=arm();if(hr<0)return {hresult:hr,status:status()};
    const target=new NativeFunction(dll.getExportByName('BridgeRegisterTarget'),'pointer',[])();
    const configure=new NativeFunction(dll.getExportByName('BridgeConfigureSettings'),'int',['pointer','pointer']);
    Interceptor.attach(target,{onEnter(args){
      if(!this.returnAddress.equals(main.base.add(0x4f35446)))return;
      // This verified call site retains its settings pointer in RBP.
      // Callback is sink+0x30; its mastering voice is sink+0x60.
      const master=args[1].add(0x30).readPointer();
      const result=configure(this.context.rbp,master);
      send({type:'configure',hresult:result});
    }});
    return {hresult:hr,status:status()};
  },
  graphics(path,root){
    const existing=Process.enumerateModules().find(m=>m.findExportByName('ReShadeVersion')!==null);
    if(existing)return {loaded:true,already_loaded:true,path:existing.path};
    const set=new NativeFunction(Process.getModuleByName('kernel32.dll').getExportByName('SetEnvironmentVariableW'),'int',['pointer','pointer']);
    set(Memory.allocUtf16String('RESHADE_BASE_PATH_OVERRIDE'),Memory.allocUtf16String(root));
    const graphics=Module.load(path);
    if(graphics.findExportByName('ReShadeVersion')===null)throw new Error('Selected DLL is not ReShade');
    const pin=new NativeFunction(Process.getModuleByName('kernel32.dll').getExportByName('GetModuleHandleExW'),'int',['uint','pointer','pointer']);
    if(!pin(5,graphics.base,Memory.alloc(Process.pointerSize)))throw new Error('Could not retain ReShade');
    return {loaded:true,path:graphics.path};
  },
  poll(){heartbeat();return status();},
  stop(){if(stop)stop();Interceptor.detachAll();return getStatus?status():null;}
};
'''

def main():
    global guard
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check',action='store_true')
    parser.add_argument('--no-dialog',action='store_true')
    parser.add_argument('--no-reshade',action='store_true')
    parser.add_argument('--seconds',type=int,default=0)
    args=parser.parse_args()
    if not 0<=args.seconds<=86400:raise RuntimeError('Duration must be 0â€“86400 seconds.')
    info=package_info()
    device=frida.get_local_device()
    matches=[p for p in device.enumerate_processes() if p.name.lower()=='geargame.exe']
    if args.check:
        print(json.dumps({'package':info,'game_pids':[p.pid for p in matches]}));return
    if matches:raise RuntimeError('Close Gears 4 fully, then start it through Gears 4 + Atmos.exe. The 12-channel request must happen before its audio initializes.')
    if hashlib.sha256((ROOT/'Gears4Spatial.dll').read_bytes()).hexdigest()!=DLL_SHA256:
        raise RuntimeError('The audio DLL does not match the tested prototype.')
    kernel=C.WinDLL('kernel32',use_last_error=True)
    kernel.CreateMutexW.argtypes=[C.c_void_p,W.BOOL,W.LPCWSTR];kernel.CreateMutexW.restype=W.HANDLE
    mutex=kernel.CreateMutexW(None,False,r'Local\Gears4SpatialPrototype')
    if not mutex:raise C.WinError(C.get_last_error())
    if C.get_last_error()==183:return
    session=None;script=None;started=False
    logs=ROOT/'gears4-spatial-logs';logs.mkdir(exist_ok=True)
    path=logs/(datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%d-%H%M%S')+'.jsonl')
    with path.open('w',encoding='utf-8',buffering=1) as log:
        diagnostic_session=False
        def record(value):
            nonlocal diagnostic_session
            if (value.get('status') or {}).get('audio_windows'):
                diagnostic_session=True
            value['time_utc']=datetime.datetime.now(datetime.timezone.utc).isoformat();log.write(json.dumps(value)+'\n')
        try:
            pid=activate(info['aumid']);guard=GameExitGuard(pid,expected_name='GearGame.exe')
            record({'phase':'game_started','pid':pid})
            session=bounded_call(lambda:device.attach(pid),10)
            script=session.create_script(AGENT);script.on('message',lambda value,data:record({'agent':value}));script.load()
            deadline=time.monotonic()+45
            while time.monotonic()<deadline:
                state=bounded_call(script.exports_sync.readiness,2)
                if state=='too_late':raise RuntimeError('Gears initialized audio before the prototype was ready. This attempt uses native audio; another fresh launch is needed.')
                if state=='ready':break
                if guard.exited.wait(.02):raise GameExited('Gears closed during setup.')
            else:raise RuntimeError('The expected audio initialization code did not become ready.')
            result=bounded_call(lambda:script.exports_sync.arm(str(ROOT/'Gears4Spatial.dll')),10)
            record({'phase':'armed',**result})
            if result['hresult']<0:raise RuntimeError(f"Audio setup failed: 0x{result['hresult']&0xffffffff:08x}")
            started=True
            graphics=next((ROOT/name for name in ['ReShade64.dll','dxgi.dll'] if (ROOT/name).exists()),None)
            if graphics and not args.no_reshade:
                try:record({'phase':'reshade',**bounded_call(lambda:script.exports_sync.graphics(str(graphics),str(ROOT)),15)})
                except Exception as exc:record({'phase':'reshade_warning','message':str(exc)})
            beginning=None;capture_deadline=time.monotonic()+90
            while not guard.exited.wait(2):
                status=bounded_call(script.exports_sync.poll,4);record({'phase':'running','status':status})
                if not status['enabled'] or not status['spatial_active']:raise RuntimeError('The spatial renderer stopped; the native downmix fallback is active.')
                if status['captured_sources']:
                    if beginning is None:beginning=time.monotonic()
                    if args.seconds and time.monotonic()-beginning>=args.seconds:break
                elif time.monotonic()>capture_deadline:raise RuntimeError('No 12-channel source was captured. The prototype has not established a working spatial mix.')
            if guard.exited.is_set():record({'phase':'game_closed'})
        except Exception:
            if guard and guard.exited.wait(.2):record({'phase':'game_closed'})
            else:raise
        finally:
            if script and not (guard and guard.exited.is_set()):
                if started:
                    try:record({'phase':'stopped','status':bounded_call(script.exports_sync.stop,3)})
                    except Exception as exc:record({'phase':'cleanup_warning','message':str(exc)})
                try:bounded_call(script.unload,2)
                except Exception:pass
            if session and not (guard and guard.exited.is_set()):
                try:bounded_call(session.detach,2)
                except Exception:pass
            kernel.CloseHandle.argtypes=[W.HANDLE];kernel.CloseHandle(mutex)
            if diagnostic_session:
                try:
                    log.flush()
                    from audio_report import write_report
                    write_report(path)
                except Exception as exc:
                    record({'phase':'report_warning','message':str(exc)})

if __name__=='__main__':
    code=0
    try:main()
    except Exception as exc:
        closed=isinstance(exc,GameExited) or (guard and guard.exited.wait(.2))
        if not closed:
            print(str(exc),file=sys.stderr);code=1
            if '--no-dialog' not in sys.argv:C.windll.user32.MessageBoxW(None,str(exc),'Gears 4 + Atmos prototype',0x10)
    except SystemExit as exc:code=exc.code if isinstance(exc.code,int) else 1
    finally:
        if guard:guard.close()
    clean_exit(code)
