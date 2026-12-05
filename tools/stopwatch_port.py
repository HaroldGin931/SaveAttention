"""Find the USB Serial/JTAG port to check before flashing a StopWatch."""

import argparse


def candidates(ports):
    # Espressif USB Serial/JTAG. Board identity also needs the firmware probe or C152 confirmation.
    return sorted({port.device for port in ports if (port.vid, port.pid) == (0x303A, 0x1001)})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="select this port when more than one candidate is connected")
    args = parser.parse_args()
    try:
        from serial.tools import list_ports
    except ImportError:
        parser.exit(1, "Use the ESP-IDF Python environment with pyserial installed.\n")

    devices = candidates(list_ports.comports())
    if args.port:
        if args.port not in devices:
            parser.exit(1, f"{args.port} is not a connected Espressif USB Serial/JTAG port.\n")
        print(args.port)
    elif len(devices) == 1:
        print(devices[0])
    elif devices:
        parser.exit(1, "Several Espressif USB ports found. Select one with --port.\n" + "\n".join(devices) + "\n")
    else:
        parser.exit(1, "No Espressif USB Serial/JTAG port found. Connect the StopWatch with a USB data cable.\n")


if __name__ == "__main__":
    main()
