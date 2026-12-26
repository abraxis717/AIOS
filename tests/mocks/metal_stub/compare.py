#!/usr/bin/env python3
"""Compares metal_stub/Metal/Metal.h with the bindings objc2-metal generates from Apple's headers.

  compare.py DIRECTORY     the unpacked crate, objc2-metal-0.3.1

Every selector and property here has to be there with the same types, every number the same.
"""
import pathlib, re, sys

TYPES = {'NSUInteger': 'NSUInteger', 'uint64_t': 'u64', 'BOOL': 'bool', 'void': '', 'CFTimeInterval': 'CFTimeInterval',
         'MTLResourceOptions': 'MTLResourceOptions', 'MTLCommandBufferStatus': 'MTLCommandBufferStatus', 'MTLSize': 'MTLSize'}

def rust(t):
    t = t.strip()
    if t in TYPES: return TYPES[t]
    if t == 'NSError **': return None                       # a Result there
    m = re.fullmatch(r'id<(\w+)>', t)
    if m: return m[1]
    if t.endswith('*') and t.split()[0].startswith(('NS', 'MTL')): return t.split()[0].rstrip('*')
    if t == 'void *': return 'c_void'
    if t == 'MTLCommandBufferHandler': return 'MTLCommandBufferHandler'
    if '^' in t: return 'Block'
    raise SystemExit(f'unknown type {t!r}')

def same(ours, theirs):
    return (ours == '' and theirs == '') or (ours != '' and re.search(rf'\b\w*{ours}\b', theirs) is not None)

root = pathlib.Path(sys.argv[1]) / 'src/generated'
stub = (pathlib.Path(__file__).parent / 'Metal/Metal.h').read_text()
checked, wrong = 0, []
for protocol, body in re.findall(r'@protocol (\w+) <NSObject>\n(.*?)@end', stub, re.S):
    text = '\n'.join(p.read_text() for p in root.glob('*.rs'))
    trait = re.search(rf'pub unsafe trait {protocol}:.*?\n    }}\n\);', text, re.S)
    if not trait: wrong.append(f'{protocol}: no such protocol'); continue
    known = {}
    for sel, args, result in re.findall(r'#\[unsafe\(method\(([^)]*)\)\)\].*?fn \w+\((.*?)\)\s*(?:->\s*(.*?))?;', trait[0], re.S):
        known[re.sub(r'(?<=:)_$', '', sel)] = (args, result or '')
    if protocol.endswith('Encoder'):         # inherited
        base = (root / 'MTLCommandEncoder.rs').read_text()
        if 'method(endEncoding)' in base: known['endEncoding'] = ('&self', '')
    members = []
    for attrs, kind, name in re.findall(r'@property\((.*?)\) (.*?)(\w+);', body):
        getter = re.search(r'getter=(\w+)', attrs)
        members.append((getter[1] if getter else name, kind, []))
    for result, rest in re.findall(r'^- \(([^)]*(?:<[^>]*>)?)\)(.*?);', body, re.S | re.M):
        parts = re.findall(r'(\w+):\(((?:[^()]|\([^()]*\))*)\)\s*\w+', rest)
        members.append((''.join(p[0] + ':' for p in parts) or rest.strip(), result, [p[1] for p in parts]))
    for sel, result, args in members:
        checked += 1
        if sel not in known: wrong.append(f'{protocol} {sel}: not there'); continue
        theirs = [a for a in re.split(r',\s*(?![^<(]*[>)])', known[sel][0].replace('\n', ' ')) if a.strip() and '&self' not in a]
        if not same(rust(result), known[sel][1]): wrong.append(f'{protocol} {sel}: gives {known[sel][1]}')
        for a, b in zip(args, theirs + [''] * len(args)):
            want = rust(a)
            if want is None and 'Result' in known[sel][1]: continue
            if want == 'Block' and 'Block' in b: continue
            if not same(want, b): wrong.append(f'{protocol} {sel}: {a} is {b!r}')
numbers = re.findall(r'(MTL(?:CommandBufferStatus|CommandBufferError))(\w+) = (\d+)', stub)
for kind, name, value in numbers:
    checked += 1
    if not re.search(rf'pub const {name}: Self = Self\({value}\);', (root / 'MTLCommandBuffer.rs').read_text()): wrong.append(f'{kind}{name} is not {value}')
resource = (root / 'MTLResource.rs').read_text()
shift = re.search(r'MTLResourceStorageModeShift: NSUInteger = (\w+)', (root.parent / 'resource.rs').read_text())
for name, value, by in re.findall(r'MTLResourceStorageMode(\w+) = (\d) << (\d)', stub):
    checked += 1
    if not re.search(rf'pub const {name}: Self = Self\({value}\);', resource) or not shift or int(shift[1]) != int(by): wrong.append(f'storage mode {name}: {shift and shift[1]}')
for w in wrong: print('DIFFERENT', w)
print(f'COMPARED={checked} DIFFERENT={len(wrong)}')
sys.exit(bool(wrong))
