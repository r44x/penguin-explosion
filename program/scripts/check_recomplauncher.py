"""Checks program/packaging/recomplauncher.json against RecompLauncher's published schema (JSON Schema
draft-07; the parts it uses). Standard library only.

    python program/scripts/check_recomplauncher.py [schema.json]

Without an argument it downloads https://recomplauncher.com/schema/recomplauncher.json. Exits 1 and lists
every problem when the file doesn't match: RecompLauncher ignores a file that doesn't (0.1.0 shipped
config[0].file as a string where the schema wants a list of places)."""
import json
import os
import re
import sys
import urllib.request

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
FILE = os.path.join(ROOT, 'program', 'packaging', 'recomplauncher.json')
URL = 'https://recomplauncher.com/schema/recomplauncher.json'
def ref(r):
    n = schema
    for p in r.lstrip('#/').split('/'): n = n[p]
    return n
T = {'object': dict, 'array': list, 'string': str, 'boolean': bool, 'null': type(None)}
def tok(v, t):
    if t == 'integer': return isinstance(v, int) and not isinstance(v, bool)
    if t == 'number': return isinstance(v, (int, float)) and not isinstance(v, bool)
    return isinstance(v, T[t])
def val(v, s, path):
    e = []
    if s is True or s == {}: return e
    if '$ref' in s: return val(v, ref(s['$ref']), path)
    if 'type' in s:
        ts = s['type'] if isinstance(s['type'], list) else [s['type']]
        if not any(tok(v, t) for t in ts): return ['%s: should be %s' % (path, '/'.join(ts))]
    if 'const' in s and v != s['const']: e.append('%s: should be %r' % (path, s['const']))
    if 'enum' in s and v not in s['enum']: e.append('%s: not one of %r' % (path, s['enum']))
    if isinstance(v, str) and 'pattern' in s and not re.search(s['pattern'], v): e.append('%s: does not match %s' % (path, s['pattern']))
    if isinstance(v, (int, float)) and not isinstance(v, bool):
        if 'minimum' in s and v < s['minimum']: e.append('%s: below minimum' % path)
        if 'maximum' in s and v > s['maximum']: e.append('%s: above maximum' % path)
    if isinstance(v, dict):
        for r in s.get('required', []):
            if r not in v: e.append('%s: missing %s' % (path, r))
        props = s.get('properties', {})
        for k, x in v.items():
            if k in props: e += val(x, props[k], path + '.' + k)
            else:
                pp = [ps for pat, ps in s.get('patternProperties', {}).items() if re.search(pat, k)]
                for ps in pp: e += val(x, ps, path + '.' + k)
                if not pp and 'additionalProperties' in s:
                    ap = s['additionalProperties']
                    if ap is False: e.append('%s: unknown key %s' % (path, k))
                    elif isinstance(ap, dict): e += val(x, ap, path + '.' + k)
    if isinstance(v, list):
        if 'minItems' in s and len(v) < s['minItems']: e.append('%s: too few items' % path)
        if 'items' in s and isinstance(s['items'], dict):
            for i, x in enumerate(v): e += val(x, s['items'], '%s[%d]' % (path, i))
    for k in ('allOf',):
        for sub in s.get(k, []): e += val(v, sub, path)
    if 'anyOf' in s and not any(not val(v, sub, path) for sub in s['anyOf']):
        e.append('%s: matches none of anyOf: %s' % (path, '; '.join(val(v, s['anyOf'][0], path)[:2])))
    if 'oneOf' in s:
        ok = [sub for sub in s['oneOf'] if not val(v, sub, path)]
        if len(ok) != 1:
            best = min((val(v, sub, path) for sub in s['oneOf']), key=len)
            e.append('%s: oneOf matched %d (closest: %s)' % (path, len(ok), '; '.join(best[:3])))
    if 'if' in s:
        if not val(v, s['if'], path):
            if 'then' in s: e += val(v, s['then'], path)
        elif 'else' in s: e += val(v, s['else'], path)
    return e


def main():
    global schema
    if len(sys.argv) > 1:
        schema = json.load(open(sys.argv[1], encoding='utf-8'))
    else:
        with urllib.request.urlopen(URL, timeout=30) as r:
            schema = json.loads(r.read().decode('utf-8'))
    doc = json.load(open(FILE, encoding='utf-8'))
    errs = val(doc, schema, '$')
    for e in errs:
        print(e)
    print('recomplauncher.json: %s' % ('%d problem(s)' % len(errs) if errs else 'valid'))
    return 1 if errs else 0


schema = None

if __name__ == '__main__':
    sys.exit(main())
