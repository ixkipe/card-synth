// PC-side USB-MIDI slave simulator: listens on a USB-MIDI device (the
// Cardputer gadget in master mode) and reports START/STOP and the timing
// clock rate. Build: csc /out:midirecv.exe midirecv.cs
//
// Usage: midirecv.exe <deviceIndex=0> <seconds=8>
using System;
using System.Runtime.InteropServices;

static class WinMM {
  public delegate void Callback(IntPtr h, uint wMsg, IntPtr inst, IntPtr dwParam1, IntPtr dwParam2);
  [DllImport("winmm.dll")] public static extern uint midiInGetNumDevs();
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] public struct MIDIINCAPS {
    public ushort wMid, wPid;
    public uint vDriverVersion;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string szPname;
    public uint dwSupport;
  }
  [DllImport("winmm.dll", CharSet = CharSet.Unicode)]
  public static extern uint midiInGetDevCapsW(uint ptr, ref MIDIINCAPS caps, uint size);
  [DllImport("winmm.dll")] public static extern uint midiInOpen(out IntPtr h, uint id, WinMM.Callback cb, IntPtr inst, uint flags);
  [DllImport("winmm.dll")] public static extern uint midiInStart(IntPtr h);
  [DllImport("winmm.dll")] public static extern uint midiInStop(IntPtr h);
  [DllImport("winmm.dll")] public static extern uint midiInClose(IntPtr h);
}

class Recv {
  static IntPtr s_h;
  static long s_clocks = 0, s_starts = 0, s_stops = 0;
  static readonly long[] s_stamp = new long[64];
  static int s_stamp_idx = 0;

  static void OnMsg(IntPtr h, uint wMsg, IntPtr inst, IntPtr p1, IntPtr p2) {
    // wMsg 0x3C1 = MIM_DATA; p1 low byte = status, next = data1
    uint msg = (uint)(long)p1;   // p2 carries the timestamp in ms
    int status = (int)(msg & 0xFF);
    if (status == 0xF8) {
      s_clocks++;
      s_stamp[s_stamp_idx & 63] = Environment.TickCount;
      s_stamp_idx++;
    } else if (status == 0xFA) s_starts++;
    else if (status == 0xFC) s_stops++;
  }

  static int Main(string[] args) {
    int dev = args.Length > 0 ? int.Parse(args[0]) : 0;
    int secs = args.Length > 1 ? int.Parse(args[1]) : 8;

    uint n = WinMM.midiInGetNumDevs();
    if (n == 0) { Console.WriteLine("no MIDI in devices"); return 1; }
    for (uint i = 0; i < n; i++) {
      var caps = new WinMM.MIDIINCAPS();
      WinMM.midiInGetDevCapsW(i, ref caps, (uint)Marshal.SizeOf(caps));
      Console.WriteLine(string.Format("  [{0}] {1}", i, caps.szPname));
    }
    if (dev >= n) { Console.WriteLine("bad device index"); return 1; }

    uint err = WinMM.midiInOpen(out s_h, (uint)dev, new WinMM.Callback(OnMsg), IntPtr.Zero, 0x30000 /* CALLBACK_FUNCTION */);
    if (err != 0) { Console.WriteLine(string.Format("midiInOpen error {0}", err)); return 1; }
    WinMM.midiInStart(s_h);
    Console.WriteLine(string.Format("listening on [{0}] for {1}s...", dev, secs));
    var sw = System.Diagnostics.Stopwatch.StartNew();
    while (sw.Elapsed.TotalSeconds < secs) System.Threading.Thread.Sleep(100);

    WinMM.midiInStop(s_h);
    WinMM.midiInClose(s_h);
    double secsActual = sw.Elapsed.TotalSeconds;
    Console.WriteLine(string.Format("received: {0} clocks ({1:F1}/s), {2} starts, {3} stops",
                      s_clocks, s_clocks / secsActual, s_starts, s_stops));
    // last 16 clock gaps in ms (jitter check)
    Console.Write("last clock gaps (ms): ");
    for (int i = 1; i < 16 && i <= s_stamp_idx; i++) {
      int a = (s_stamp_idx - i) & 63, b = (s_stamp_idx - i - 1) & 63;
      Console.Write("{0} ", s_stamp[a] - s_stamp[b]);
    }
    Console.WriteLine();
    return 0;
  }
}
