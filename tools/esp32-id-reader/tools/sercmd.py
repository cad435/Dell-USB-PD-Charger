"""Send console command(s) to an ESP32 serial tool and print the reply.
Usage: python sercmd.py COM6 "<command>[; <command> ...]" <seconds> [--reset] [--gap=0.25]
Several commands separated by ';' are sent one after another, --gap seconds apart.
Opens the port without toggling DTR/RTS (no reset) unless --reset is given."""
import serial, sys, time

port, cmd, secs = sys.argv[1], sys.argv[2], float(sys.argv[3])
reset = "--reset" in sys.argv[4:]
gap = next((float(a.split("=", 1)[1]) for a in sys.argv[4:] if a.startswith("--gap=")), 0.25)

s = serial.Serial()
s.port, s.baudrate, s.timeout = port, 115200, 0.2
s.dtr = False
s.rts = False
s.open()
if reset:
    s.rts = True; time.sleep(0.1); s.rts = False
    time.sleep(1.5)
s.reset_input_buffer() if not reset else None
buf = b""
cmds = [c.strip() for c in cmd.split(";") if c.strip()]
for i, c in enumerate(cmds):
    s.write((c + "\n").encode())
    if i + 1 < len(cmds):
        t1 = time.time()
        while time.time() - t1 < gap:
            buf += s.read(4096)
t0 = time.time()
while time.time() - t0 < secs:
    buf += s.read(4096)
s.close()
sys.stdout.write(buf.decode("utf-8", "replace"))
