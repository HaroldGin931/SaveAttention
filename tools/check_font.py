#!/usr/bin/env python3
"""Check that StopWatch's generated bitmap font covers GB2312 Han and samples."""

import re
from pathlib import Path


def gb2312_han():
    characters = set()
    for lead in range(0xB0, 0xF8):
        for trail in range(0xA1, 0xFF):
            try:
                characters.add(ord(bytes((lead, trail)).decode('gb2312')))
            except UnicodeDecodeError:
                continue
    return characters


def main():
    font = Path(__file__).resolve().parents[1] / 'main/fonts/notification_font.c'
    glyphs = {int(codepoint, 16) for codepoint in re.findall(r'/\* U\+([\dA-F]+) ', font.read_text())}
    groups = {
        'GB2312 Han': gb2312_han(),
        'Basic Han': set(range(0x4E00, 0xA000)),
        'Han Extension A': set(range(0x3400, 0x4DC0)),
        'Display samples': set(map(ord, '语音邱闫翟喆龘㐂🔔😊😂')),
    }
    failed = False
    for name, characters in groups.items():
        missing = characters - glyphs
        print(f'{name}: {len(characters) - len(missing)}/{len(characters)}')
        if missing:
            sample = ', '.join(f'U+{codepoint:04X}' for codepoint in sorted(missing)[:12])
            print(f'  Missing ({len(missing)}): {sample}')
        if name in ('GB2312 Han', 'Display samples') and missing:
            failed = True
    return int(failed)


if __name__ == '__main__':
    raise SystemExit(main())
