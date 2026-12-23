"""Shows the results in ctest's JUnit file on the page of a GitHub run.

Its logs need an account. These notes do not.
"""
import sys
from xml.etree import ElementTree


def note(level, title, lines):
    text = "\n".join(lines).replace("%", "%25").replace("\r", "").replace("\n", "%0A")
    print(f"::{level} title={title}::{text}")


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    passed = []
    for test in ElementTree.parse(sys.argv[1]).iter("testcase"):
        output = (test.findtext("system-out") or "").strip().splitlines()
        name = f"{test.get('name')} ({float(test.get('time')):.1f} s)"
        if test.get("status") == "run":
            passed.append(": ".join([name, *output[-1:]]))
        else:
            note("error", f"{name} failed", output[-40:])
    note("notice", "Passed", passed)


if __name__ == "__main__":
    main()
