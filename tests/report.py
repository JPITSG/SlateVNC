"""Shows the results in ctest's JUnit file on the page of a GitHub run.

Its logs need an account. These notes do not.
"""
import sys
from xml.etree import ElementTree


def note(level, title, text):
    text = text.replace("%", "%25").replace("\r", "").replace("\n", "%0A")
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
            # GitHub cuts off longer notes, so split them. It shows ten per step.
            text = "\n".join(output)[-32000:]
            for start in range(0, len(text) or 1, 4000):
                note("error", f"{name} failed, part {start // 4000 + 1}", text[start:start + 4000])
    note("notice", "Passed", "\n".join(passed))


if __name__ == "__main__":
    main()
