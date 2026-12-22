// wp.exe RATE BYTES SECONDS event|push PERIOD_MS [STALL_MS: every 500 events sleep 1x, 2x, 3x... this long] : numbered frames, WASAPI exclusive, straight to BrickToDAP DAC
using System; using System.Runtime.InteropServices; using System.Threading; using System.Diagnostics;
[ComImport,Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")] class Enumr{}
[ComImport,Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IEnumr{
 [PreserveSig]int EnumAudioEndpoints(int flow,int mask,out IColl c); }
[ComImport,Guid("0BD7A1BE-7A1A-44DB-8397-CC5392387B5E"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IColl{
 [PreserveSig]int GetCount(out int n); [PreserveSig]int Item(int i,out IDev d);}
[ComImport,Guid("D666063F-1587-4E43-81F1-B948E807363F"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IDev{
 [PreserveSig]int Activate(ref Guid id,int ctx,IntPtr p,[MarshalAs(UnmanagedType.IUnknown)]out object o);
 [PreserveSig]int OpenPropertyStore(int a,out IProps p);}
[ComImport,Guid("886d8eeb-8cf2-4446-8d02-cdba1dbdcf99"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IProps{
 [PreserveSig]int GetCount(out int n);[PreserveSig]int GetAt(int i,out PK k);[PreserveSig]int GetValue(ref PK k,out PV v);}
[StructLayout(LayoutKind.Sequential)] struct PK{public Guid g;public int pid;}
[StructLayout(LayoutKind.Sequential)] struct PV{public short vt;public short a,b,c;public IntPtr p;public IntPtr q;}
[ComImport,Guid("1CB9AD4C-DBFA-4c32-B178-C2F568A703B2"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface ICli{
 [PreserveSig]int Initialize(int mode,int flags,long dur,long per,IntPtr fmt,IntPtr sess);
 [PreserveSig]int GetBufferSize(out int n);[PreserveSig]int GetStreamLatency(out long l);[PreserveSig]int GetCurrentPadding(out int n);
 [PreserveSig]int IsFormatSupported(int m,IntPtr f,IntPtr c);[PreserveSig]int GetMixFormat(out IntPtr f);[PreserveSig]int GetDevicePeriod(out long d,out long m);
 [PreserveSig]int Start();[PreserveSig]int Stop();[PreserveSig]int Reset();[PreserveSig]int SetEventHandle(IntPtr h);
 [PreserveSig]int GetService(ref Guid id,[MarshalAs(UnmanagedType.IUnknown)]out object o);}
[ComImport,Guid("F294ACFC-3146-4483-A7BF-ADDCA7C260E2"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IRen{
 [PreserveSig]int GetBuffer(int n,out IntPtr p);[PreserveSig]int ReleaseBuffer(int n,int f);}
[ComImport,Guid("CD63314F-3FBA-4a1b-812C-EF96358728E7"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IClk{
 [PreserveSig]int GetFrequency(out long f);[PreserveSig]int GetPosition(out long p,out long q);}
class P{ static ulong n=1; static int B;
 static void Ck(int hr,string w){ if(hr<0){Console.WriteLine(w+" failed 0x"+hr.ToString("x8"));Environment.Exit(1);} }
 static void Fill(IntPtr p,int f){ byte[] o=new byte[f*2*B]; int k=0; for(int i=0;i<f;i++,n++){ uint l=(uint)n, r=B==2?(uint)((n>>16)^0x5a5a):~(uint)n;
   for(int j=0;j<B;j++)o[k++]=(byte)(l>>(8*j)); for(int j=0;j<B;j++)o[k++]=(byte)(r>>(8*j)); } Marshal.Copy(o,0,p,o.Length); }
 [DllImport("avrt.dll",CharSet=CharSet.Unicode)] static extern IntPtr AvSetMmThreadCharacteristicsW(string s,ref int i);
 static void Mark(Stopwatch w,ref double lw,ref double mx,double lim,System.Collections.Generic.List<string> l){ double x=w.Elapsed.TotalSeconds; if(lw>0&&x-lw>mx)mx=x-lw; if(lw>0&&x-lw>lim&&l.Count<60)l.Add("late wake t="+x.ToString("F3")+" gap="+((x-lw)*1000).ToString("F1")+"ms next frame="+n); lw=x; }
 static void Main(string[] a){ int rate=int.Parse(a[0]); B=int.Parse(a[1]); double sec=double.Parse(a[2]); bool ev=a[3]=="event"; long per=(long)(double.Parse(a[4])*10000);
  IColl c; Ck(((IEnumr)new Enumr()).EnumAudioEndpoints(0,1,out c),"enum"); int cnt; c.GetCount(out cnt); IDev dev=null;
  PK k=new PK{g=new Guid("a45c254e-df1c-4efd-8020-67d146a850e0"),pid=14};
  for(int i=0;i<cnt;i++){ IDev d;c.Item(i,out d);IProps ps;d.OpenPropertyStore(0,out ps);PV v;ps.GetValue(ref k,out v); if(Marshal.PtrToStringUni(v.p).Contains("BrickToDAP"))dev=d; }
  if(dev==null){Console.WriteLine("device not found");return;}
  IntPtr f=Marshal.AllocHGlobal(40); int al=2*B; short[] h={unchecked((short)0xFFFE),2}; Marshal.Copy(h,0,f,2); Marshal.WriteInt32(f,4,rate); Marshal.WriteInt32(f,8,rate*al);
  Marshal.WriteInt16(f,12,(short)al);Marshal.WriteInt16(f,14,(short)(8*B));Marshal.WriteInt16(f,16,22);Marshal.WriteInt16(f,18,(short)(8*B));Marshal.WriteInt32(f,20,3);
  Marshal.Copy(new Guid("00000001-0000-0010-8000-00aa00389b71").ToByteArray(),0,f+24,16);
  Guid ic=new Guid("1CB9AD4C-DBFA-4c32-B178-C2F568A703B2"),ir=new Guid("F294ACFC-3146-4483-A7BF-ADDCA7C260E2"),ik=new Guid("CD63314F-3FBA-4a1b-812C-EF96358728E7"); object o; ICli cl=null; int hr=0;
  for(int t=0;t<2;t++){ Ck(dev.Activate(ref ic,23,IntPtr.Zero,out o),"activate"); cl=(ICli)o; long dd,mm; cl.GetDevicePeriod(out dd,out mm); if(t==0)Console.WriteLine("device period default "+dd/1e4+" ms, min "+mm/1e4+" ms");
   hr=cl.Initialize(1,ev?0x40000:0,ev?per:per*4,ev?per:0,f,IntPtr.Zero);
   if(hr==unchecked((int)0x88890019)){int bs;cl.GetBufferSize(out bs);per=(long)(1e7*bs/rate+0.5);Console.WriteLine("realign to "+bs);continue;} break; }
  Ck(hr,"initialize"); int buf;cl.GetBufferSize(out buf); AutoResetEvent e=new AutoResetEvent(false); if(ev)Ck(cl.SetEventHandle(e.SafeWaitHandle.DangerousGetHandle()),"event");
  Ck(cl.GetService(ref ir,out o),"render"); IRen r=(IRen)o; Ck(cl.GetService(ref ik,out o),"clock"); IClk ck=(IClk)o; IntPtr p;
  Thread.CurrentThread.Priority=ThreadPriority.Highest; int ti=0; AvSetMmThreadCharacteristicsW("Pro Audio",ref ti);
  Ck(r.GetBuffer(buf,out p),"get"); Fill(p,buf); r.ReleaseBuffer(buf,0); Ck(cl.Start(),"start"); Stopwatch w=Stopwatch.StartNew(); int late=0,ne=0; double lw=0,mx=0; var ev2=new System.Collections.Generic.List<string>(); double lim=ev?per/1e7*1.5:per/1e7*2.5; long hz,p0=0,q0=0,p1=0,q1=0; ck.GetFrequency(out hz);
  while(w.Elapsed.TotalSeconds<sec){
   if(ev){ if(!e.WaitOne(1000)){late++;continue;} ne++; Mark(w,ref lw,ref mx,lim,ev2); if(a.Length>5&&ne%500==0){ int z=int.Parse(a[5])*(ne/500); Console.WriteLine("stall "+z+" ms before frame "+n); Thread.Sleep(z); } if(r.GetBuffer(buf,out p)>=0){Fill(p,buf);r.ReleaseBuffer(buf,0);} else late++; }
   else { Thread.Sleep((int)(per/20000)+1); Mark(w,ref lw,ref mx,lim,ev2); int pad; cl.GetCurrentPadding(out pad); int g=buf-pad; if(pad==0)late++; if(g>0&&r.GetBuffer(g,out p)>=0){Fill(p,g);r.ReleaseBuffer(g,0);} }
   if(p0==0&&w.Elapsed.TotalSeconds>2)ck.GetPosition(out p0,out q0); }
  ck.GetPosition(out p1,out q1); double s=w.Elapsed.TotalSeconds; cl.Stop();
  foreach(var q in ev2)Console.WriteLine(q); Console.WriteLine("max wake gap ms="+(mx*1000).ToString("F1")); Console.WriteLine("mode="+a[3]+" buffer="+buf+" events="+ne+" sent="+(n-1)+" late="+late+" secs="+s.ToString("F2")+" device_rate="+(((p1-p0)/(double)hz)/((q1-q0)/1e7)*rate).ToString("F2")); } }