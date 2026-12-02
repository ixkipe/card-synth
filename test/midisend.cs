// PC-side USB-MIDI master simulator: sends START + timing clocks at a
// given BPM over winmm to a connected USB-MIDI device (the Cardputer
// gadget), then STOP. Used to exercise CardSynth's slave chain without
// the Anbernic. Build: csc /out:midisend.exe midisend.cs
//
// Usage: midisend.exe <deviceIndex=0> <bpm=120> <seconds=8>
using System;
using System.Runtime.InteropServices;

static class WinMM {
  [DllImport("winmm.dll")] public static extern uint midiOutGetNumDevs();
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] public struct MIDIOUTCAPS {
    public ushort wMid, wPid;
    public uint vDriverVersion;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string szPname;
    public ushort wTechnology, wVoices, wNotes, wChannelMask;
    public uint dwSupport;
  }
  [DllImport("winmm.dll", CharSet = CharSet.Unicode)]
  public static extern uint midiOutGetDevCapsW(uint ptr, ref MIDIOUTCAPS caps, uint size);
  [DllImport("winmm.dll")] public static extern uint midiOutOpen(out IntPtr h, uint id, IntPtr cb, IntPtr inst, uint flags);
  [DllImport("winmm.dll")] public static extern uint midiOutShortMsg(IntPtr h, uint msg);
  [DllImport("winmm.dll")] public static extern uint midiOutClose(IntPtr h);
}

class Send {
  static int Main(string[] args) {
    int dev = args.Length > 0 ? int.Parse(args[0]) : 0;
    double bpm = args.Length > 1 ? double.Parse(args[1]) : 120.0;
    int secs = args.Length > 2 ? int.Parse(args[2]) : 8;

    uint n = WinMM.midiOutGetNumDevs();
    if (n == 0) { Console.WriteLine("no MIDI out devices"); return 1; }
    for (uint i = 0; i < n; i++) {
      var caps = new WinMM.MIDIOUTCAPS();
      WinMM.midiOutGetDevCapsW(i, ref caps, (uint)Marshal.SizeOf(caps));
      Console.WriteLine(string.Format("  [{0}] {1} (tech {2})", i, caps.szPname, caps.wTechnology));
    }
    if (dev >= n) { Console.WriteLine("bad device index"); return 1; }

    IntPtr h;
    uint err = WinMM.midiOutOpen(out h, (uint)dev, IntPtr.Zero, IntPtr.Zero, 0);
    if (err != 0) { Console.WriteLine(string.Format("midiOutOpen error {0}", err)); return 1; }
    Console.WriteLine(string.Format("sending on [{0}]: START, clocks @ {1} BPM for {2}s, STOP", dev, bpm, secs));

    // FA = start
    WinMM.midiOutShortMsg(h, 0xFA);
    double intervalMs = 60000.0 / (bpm * 24.0);
    var sw = System.Diagnostics.Stopwatch.StartNew();
    long t0 = sw.ElapsedMilliseconds;
    long clocks = 0;
    while (sw.Elapsed.TotalSeconds < secs) {
      WinMM.midiOutShortMsg(h, 0xF8);
      clocks++;
      // clock k at k*interval since t0 (not elapsed + k*interval)
      var next = t0 + (long)Math.Round(clocks * intervalMs);
      int wait = (int)(next - sw.ElapsedMilliseconds);
      if (wait > 0) System.Threading.Thread.Sleep(wait);
    }
    WinMM.midiOutShortMsg(h, 0xFC);   // FC = stop
    WinMM.midiOutClose(h);
    Console.WriteLine(string.Format("done: {0} clocks sent", clocks));
    return 0;
  }
}
