# `contrib/ninebot` — helper peers for the dashboard machine

`bes2003-tft` models the dashboard, not the rest of the scooter. The firmware
waits for a **VCU** (vehicle control unit) to answer on the vehicle-bus UART
before it releases the A7 cores and shows the UI, and the Bluetooth/Wi-Fi
models expect an external peer. These small, dependency-free Python scripts
provide those peers on loopback. They open no serial port, no radio and no
network interface other than `127.0.0.1`.

| File | Purpose |
| --- | --- |
| `tools/vcu_bridge.py` | plays the VCU on the vehicle-bus UART; **required to boot the dashboard** |
| `tools/vcu_registers.json` | register table the bridge answers with (optional; built-in defaults exist) |
| `tools/nsh_console.py` | attaches to the guest NuttShell over UART0 (loopback only) |
| `tools/tpms_controller.py` | simulates the two BLE tire-pressure sensors over `bt-chardev` |

Python 3.8+, standard library only.

## Booting the dashboard

```bash
# terminal 1
qemu-system-arm \
  -M bes2003-tft,flash0=flash0.bin,flash1=flash1.bin,persist=off,pacer=on \
  -accel tcg,thread=multi -display sdl \
  -monitor tcp:127.0.0.1:5555,server=on,wait=off \
  -serial file:console.log -serial null \
  -serial tcp:127.0.0.1:4602,server=on,wait=off -serial null

# terminal 2
python3 contrib/ninebot/tools/vcu_bridge.py \
  --dashboard-port 4602 \
  --experimental-bootstrap --simulate-power-on \
  --log vcu-bus.log
```

The bridge retries every two seconds until QEMU listens, so either order works.

Options that matter:

- `--experimental-bootstrap` — answers the vendor `0x91` queries the dashboard
  sends while probing the bus. This is a QEMU-only hypothesis, not captured
  from a real VCU.
- `--simulate-power-on` — after the dashboard's boot notification, writes TFT
  mode `0x25 = 1` once. This is what makes the dashboard light up without
  pressing a physical button. Never use it together with a real vehicle.
- `--table FILE` — use your own register table instead of the bundled one.
- `--log FILE` — hex traffic log.

Without a responder the AP stays up, the A7 cores never start, and the screen
stays dark. That is the model behaving as designed.

## Guest shell

Add a second serial as a TCP server and attach the relay:

```bash
# QEMU: -serial tcp:127.0.0.1:4601,server=on,wait=off
python3 contrib/ninebot/tools/nsh_console.py \
  --port 4601 --control-port 4605 --log nsh.log
```

Then send commands to `127.0.0.1:4605` (newline terminated). The relay mirrors
everything to `nsh.log`.

Note that the guest console and the audio/RPTUN bring-up share the same UART
and RPMsg path; on this firmware a manual `rptun start /dev/rptun/audio` while
the console is relaying has been observed to hit an A7 data abort in the
notify path. The default boot flow does not send it.

## Simulated TPMS sensors

Pass an external controller to the machine and let the script be that
controller:

```bash
# QEMU machine options:
#   bt-chardev=tpms
# QEMU chardev:
#   -chardev socket,id=tpms,host=127.0.0.1,port=4606,server=on,wait=off

python3 contrib/ninebot/tools/tpms_controller.py \
  --port 4606 --controls-file controls.json --log tpms-hci.jsonl
```

`controls.json` holds the pressures and temperatures, for example:

```json
{"front_pressure_bar": 2.5, "rear_pressure_bar": 2.6,
 "front_tire_temp_c": 25, "rear_tire_temp_c": 30, "tpms_bind_seq": 1}
```

The dashboard only accepts advertisements from sensors it has bound, so the
sensors must be bound first: run the bridge with `--controls-file` pointing at
the same JSON and bump `tpms_bind_seq` to send the bind command on the vehicle
bus. After that the controller answers the guest's HCI scan commands and
injects advertising reports; the dashboard's tire-pressure page then shows the
values above. Raising `tpms_bind_seq` again re-sends the binding.

This is a model of the sensors, not a Bluetooth radio: no host Bluetooth
adapter is used, and the fixed MAC addresses are part of the simulation.

## License

These helpers are part of the fork and are distributed under the same
GPL-2.0-or-later terms as the rest of the repository. No firmware image is
included.
