"""Run a pair of local native fixtures and save their measured counters."""
import argparse
import json
from pathlib import Path
import subprocess
import time


def fields(line):
    return {key: (float(value) if "." in value else int(value))
            for key, value in (pair.split("=") for pair in line.split()[1:])}


def main():
    parser = argparse.ArgumentParser()
    for name in ("host", "client", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--cycles", type=int, default=3000)
    args = parser.parse_args()
    start = time.monotonic()
    with args.output.with_suffix(".client.log").open("w") as errors:
        client = subprocess.Popen([args.client, "--paced-cycles", str(args.cycles)],
                                  stdout=subprocess.PIPE, stderr=errors, text=True)
        try:
            greeting = client.stdout.readline().strip().split()
            if len(greeting) != 2 or greeting[0] != "READY":
                raise RuntimeError(f"client startup: {greeting}")
            sender = subprocess.run([args.host, greeting[1], str(args.cycles)], capture_output=True,
                                    text=True, timeout=args.cycles / 50 + 15)
            received, _ = client.communicate(timeout=8)
            result = dict(cycles=args.cycles, elapsedSeconds=round(time.monotonic() - start, 3),
                          hostBinary=args.host.name, clientBinary=args.client.name,
                          host=fields(sender.stdout.strip()) if sender.stdout.strip() else {},
                          client=fields(received.strip()) if received.strip() else {},
                          hostExit=sender.returncode, clientExit=client.returncode, hostError=sender.stderr.strip())
            args.output.write_text(json.dumps(result, indent=2) + "\n")
            print(result)
            if (sender.returncode or client.returncode or result["client"].get("verifiedBytes") != args.cycles * 61440):
                raise SystemExit(1)
        finally:
            if client.poll() is None:
                client.kill()
                client.wait()


if __name__ == "__main__":
    main()
