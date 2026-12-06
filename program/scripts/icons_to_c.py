"""Bakes the overlay's button prompts into libs/kenney/prompts.h (standard library only).

The icons are Kenney's Input Prompts 1.5 (CC0, libs/kenney/License.txt), taken from each device's
Vector/ folder. Their SVGs are 64x64 and use only M, L and Q path commands. Each icon keeps two
layers: the white shapes, drawn in the text colour, and the highlighted part (red in Kenney's art,
such as the pressed side of a D-pad), drawn in the accent colour, as the PCUP Overlay design does.
Coordinates are stored in 1/16 units of the 64x64 box; the program fills them at any size.

usage: python icons_to_c.py <kenney_input-prompts_1.5 folder>"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
OUT = os.path.join(ROOT, 'libs', 'kenney', 'prompts.h')

KEYBOARD = ['keyboard_arrow_up', 'keyboard_arrow_down', 'keyboard_arrow_left', 'keyboard_arrow_right',
            'keyboard_q', 'keyboard_e', 'keyboard_r', 'keyboard_f1', 'keyboard_enter', 'keyboard_numpad_enter',
            'keyboard_escape', 'keyboard_space_icon', 'keyboard_tab', 'keyboard_backspace',
            'mouse_left', 'mouse_right', 'mouse_scroll', 'mouse_side_back', 'mouse_side_forward', 'mouse']

# The logical pad inputs (the order of UIP_PAD_* in ui_prompts.h) and each family's icon for them.
PAD_INPUTS = ['south', 'east', 'west', 'north', 'lb', 'rb', 'lt', 'rt', 'start', 'back', 'guide', 'l3', 'r3',
              'dpad', 'dpad_up', 'dpad_down', 'dpad_left', 'dpad_right', 'dpad_horizontal', 'dpad_vertical',
              'stick_l', 'stick_l_up', 'stick_l_down', 'stick_l_left', 'stick_l_right',
              'stick_r', 'stick_r_up', 'stick_r_down', 'stick_r_left', 'stick_r_right']


def pad_family(folder, prefix, face, shoulders, start, back, guide, dpad=None):
    names = [prefix + face[0], prefix + face[1], prefix + face[2], prefix + face[3]] + shoulders + [start, back, guide]
    stick = prefix.replace('_button_', '_')
    names += [stick + 'stick_l_press', stick + 'stick_r_press']
    d = dpad or stick + 'dpad'
    names += [d, d + '_up', d + '_down', d + '_left', d + '_right', d + '_horizontal', d + '_vertical']
    for s in ('l', 'r'):
        names += [stick + 'stick_' + s] + [stick + 'stick_%s_%s' % (s, k) for k in ('up', 'down', 'left', 'right')]
    return folder, names


FAMILIES = [
    # (C name, folder, icon per PAD_INPUTS)
    ('xbox',) + pad_family('Xbox Series', 'xbox_button_', ['a', 'b', 'x', 'y'],
                           ['xbox_lb', 'xbox_rb', 'xbox_lt', 'xbox_rt'], 'xbox_button_menu', 'xbox_button_view', 'xbox_guide'),
    ('playstation',) + pad_family('PlayStation Series', 'playstation_button_', ['cross', 'circle', 'square', 'triangle'],
                                  ['playstation_trigger_l1', 'playstation_trigger_r1', 'playstation_trigger_l2',
                                   'playstation_trigger_r2'], 'playstation5_button_options',
                                  'playstation5_button_create', 'playstation_button_analog'),
    # SDL's south button on a Nintendo pad is the one labelled B
    ('switch',) + pad_family('Nintendo Switch', 'switch_button_', ['b', 'a', 'y', 'x'],
                             ['switch_button_l', 'switch_button_r', 'switch_button_zl', 'switch_button_zr'],
                             'switch_button_plus', 'switch_button_minus', 'switch_button_home'),
    ('steamdeck',) + pad_family('Steam Deck', 'steamdeck_button_', ['a', 'b', 'x', 'y'],
                                ['steamdeck_button_l1', 'steamdeck_button_r1', 'steamdeck_button_l2',
                                 'steamdeck_button_r2'], 'steamdeck_button_options', 'steamdeck_button_view',
                                'steamdeck_button_guide'),
]

NUM = re.compile(r'-?\d+(?:\.\d+)?')


def parse_svg(path):
    """[(layer, [(cmd, coords...)])]: layer 0 for white, 1 for the highlight colour."""
    text = open(path, encoding='utf-8').read()
    out = []
    for m in re.finditer(r'<path[^>]*?fill="([^"]+)"[^>]*?d="([^"]+)"', text):
        fill, d = m.group(1).upper(), m.group(2)
        if fill in ('#FFFFFF', '#FCFCFC'):
            layer = 0
        elif fill == '#E73246':
            layer = 1
        else:
            raise SystemExit('%s: unexpected fill %s' % (path, fill))
        cmds, cmd, nums = [], None, []
        for tok in re.findall(r'[MLQZmlqz]|-?\d+(?:\.\d+)?', d):
            if tok in 'MLQZmlqz':
                if tok.islower():
                    raise SystemExit('%s: relative commands are not supported' % path)
                cmd = tok
                if cmd == 'Z':
                    cmds.append(('Z',))
                continue
            nums.append(float(tok))
            need = {'M': 2, 'L': 2, 'Q': 4}[cmd]
            if len(nums) == need:
                cmds.append((cmd,) + tuple(nums))
                nums = []
                if cmd == 'M':
                    cmd = 'L'   # further pairs after M are line-tos
        out.append((layer, cmds))
    return out


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    src = sys.argv[1]
    icons = []   # (enum name, file name, layers)
    seen = set()

    def add(folder, name):
        if name in seen:
            return
        seen.add(name)
        path = os.path.join(src, folder, 'Vector', name + '.svg')
        if not os.path.exists(path):
            raise SystemExit('missing ' + path)
        icons.append((name, parse_svg(path)))

    for name in KEYBOARD:
        add('Keyboard & Mouse', name)
    for _, folder, names in FAMILIES:
        assert len(names) == len(PAD_INPUTS), (folder, len(names))
        for n in names:
            add(folder, n)

    ops, coords, table = [], [], []
    for name, paths in icons:
        first_op, first_c = len(ops), len(coords)
        for layer, cmds in paths:
            for c in cmds:
                if c[0] == 'M':
                    ops.append(0 | layer << 2)
                elif c[0] == 'L':
                    ops.append(1 | layer << 2)
                elif c[0] == 'Q':
                    ops.append(2 | layer << 2)
                else:
                    continue   # contours are closed by the filler
                coords.extend(int(round(v * 16)) for v in c[1:])
        table.append((name, first_op, len(ops) - first_op, first_c))

    lines = ['/* Generated by program/scripts/icons_to_c.py from Kenney Input Prompts 1.5 (CC0, License.txt',
             '   beside this file). Do not edit. Each icon is a run of path operations in a 64x64 box:',
             '   op bits 0-1: 0 move, 1 line, 2 quadratic curve; bit 2: the highlight layer. Coordinates are',
             '   in 1/16 units, two per point (four for a curve: control, then end). */',
             '#ifndef PEN_KENNEY_PROMPTS_H', '#define PEN_KENNEY_PROMPTS_H', '', '#include <stdint.h>', '',
             'typedef struct { const char *name; uint32_t first_op, nops, first_coord; } uip_icon;', '']
    lines.append('enum {')
    for name, *_ in table:
        lines.append('    UIP_%s,' % name.upper())
    lines.append('    UIP_ICONS')
    lines.append('};')
    lines.append('')
    lines.append('static const uint8_t uip_ops[%d] = {' % len(ops))
    for k in range(0, len(ops), 48):
        lines.append('    ' + ','.join(str(v) for v in ops[k:k + 48]) + ',')
    lines.append('};')
    lines.append('static const int16_t uip_coords[%d] = {' % len(coords))
    for k in range(0, len(coords), 24):
        lines.append('    ' + ','.join(str(v) for v in coords[k:k + 24]) + ',')
    lines.append('};')
    lines.append('static const uip_icon uip_icons[UIP_ICONS] = {')
    for name, fo, no, fc in table:
        lines.append('    {"%s", %d, %d, %d},' % (name, fo, no, fc))
    lines.append('};')
    lines.append('')
    lines.append('/* Each controller family\'s icon for the pad inputs, in the order of UIP_PAD_* (ui_prompts.h). */')
    lines.append('#define UIP_PAD_INPUTS %d' % len(PAD_INPUTS))
    lines.append('static const uint16_t uip_family_icons[%d][UIP_PAD_INPUTS] = {' % len(FAMILIES))
    for cname, folder, names in FAMILIES:
        lines.append('    { /* %s */' % cname)
        for k in range(0, len(names), 4):
            lines.append('        ' + ' '.join('UIP_%s,' % n.upper() for n in names[k:k + 4]))
        lines.append('    },')
    lines.append('};')
    lines += ['', '#endif', '']
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    with open(OUT, 'w', newline='\n') as fh:
        fh.write('\n'.join(lines))
    print('%d icons, %d path operations, %d coordinates -> %s' % (len(icons), len(ops), len(coords), OUT))


if __name__ == '__main__':
    main()
