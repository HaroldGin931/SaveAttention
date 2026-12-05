"""Read the StopWatch's saved notification feedback over USB."""

import argparse
import json
import sys
import time


def read_feedback(connection, timeout=10):
    connection.reset_input_buffer()
    connection.write(b"feedback\n")
    deadline = time.monotonic() + timeout
    records = []
    buffer = bytearray()
    while time.monotonic() < deadline:
        buffer.extend(connection.read_until(b"\n", size=8192))
        if len(buffer) > 8192:
            raise ValueError("USB feedback line is too long")
        if not buffer.endswith(b"\n"):
            continue
        line = bytes(buffer).strip()
        buffer.clear()
        if line.startswith(b"STOPWATCH_FEEDBACK_JSON "):
            record = json.loads(line.split(b" ", 1)[1])
            if not isinstance(record, dict) or type(record.get("sequence")) is not int:
                raise ValueError("invalid feedback record")
            records.append(record)
        elif line.startswith(b"STOPWATCH_FEEDBACK_END "):
            count = int(line.split(b" ", 1)[1])
            if count != len(records):
                raise ValueError(f"expected {count} feedback records, received {len(records)}")
            return sorted(records, key=lambda record: record["sequence"])
        elif line.startswith(b"STOPWATCH_FEEDBACK_ERROR "):
            raise ValueError(line.split(b" ", 1)[1].decode("utf-8", errors="replace"))
    raise TimeoutError("the StopWatch did not finish exporting feedback")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="StopWatch USB serial port")
    args = parser.parse_args()
    try:
        import serial
    except ImportError:
        parser.exit(1, "Use the ESP-IDF Python environment with pyserial installed.\n")

    try:
        connection = serial.Serial(baudrate=115200, timeout=0.25, write_timeout=1)
        connection.port = args.port
        connection.dtr = False
        connection.rts = False
        with connection:
            records = read_feedback(connection)
    except (OSError, TimeoutError, ValueError) as error:
        parser.exit(1, f"Could not export feedback: {error}\n")
    json.dump(records, sys.stdout, ensure_ascii=False, indent=2)
    print()


if __name__ == "__main__":
    main()
