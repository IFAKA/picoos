#!/usr/bin/env python3
"""Makes src/tg_table.h: how long every part of Telegram's answers is, so tg.c can step over what it does not read.
Usage: python3 -I tools/tl.py SCHEMA > src/tg_table.h      SCHEMA: https://core.telegram.org/schema, saved (HTML or TL).
A newer schema changes the layer too: LAYER and the ids in tg.c have to follow it."""
import collections, html, re, sys

ROOTS = ["messages.Dialogs", "messages.Messages", "contacts.Found"]
WORDS = {"int": 1, "long": 2, "double": 2, "int128": 4, "int256": 8, "Bool": 1}
SKIP, TEXT, OBJECT, FLAGS, WORDS_OF, TEXTS, OBJECTS, END = range(8)  # the same in tg.c
IF = 8


def load(path):
    text = html.unescape(re.sub(r"<[^>]+>", "", open(path, encoding="utf8").read()))
    types, functions = collections.defaultdict(list), False
    for line in text.split("\n"):
        functions = functions and "---types---" not in line or "---functions---" in line
        m = re.match(r"\s*([\w.]+)#([0-9a-f]+)\s*(?:\{[^}]*\}\s*)*(.*?)\s*=\s*([\w.]+);\s*$", line)
        if m and not functions:
            types[m[4]].append((int(m[2], 16), m[1], [p.split(":", 1) for p in m[3].split()]))
    layer = re.search(r"[Ll]ayer\s+(\d+)", text)
    return types, layer and layer[1]


def reached(types, roots):
    """Everything the answers can hold, and every constructor of it."""
    seen, todo = {}, list(roots)
    while todo:
        name = todo.pop()
        if name in seen:
            continue
        seen[name] = types[name]
        assert seen[name], "no such type: " + name
        for _, _, params in seen[name]:
            for _, kind in params:
                kind = re.sub(r"^Vector<(.*)>$", r"\1", kind.split("?")[-1])
                if kind not in WORDS and kind not in ("string", "bytes", "true", "#"):
                    todo.append(kind)
    return seen


def operations(params):
    """What a constructor holds, as bytes for step() in tg.c."""
    out, flags, plain = bytearray(), [], 0
    for name, kind in params + [("", "end")]:
        when, kind = kind.split("?") if "?" in kind else (None, kind)
        if kind == "true":
            continue
        if kind in WORDS and not when and plain + WORDS[kind] < 16:
            plain += WORDS[kind]
            continue
        if plain:
            out.append(SKIP | plain << 4)
            plain = 0
        if kind in WORDS and not when:
            plain = WORDS[kind]
            continue
        inside = re.match(r"Vector<(.*)>$", kind)
        what = inside[1] if inside else kind
        assert re.match(r"\w[\w.]*$|#$", what), what
        if kind == "end":
            op = END
        elif kind == "#":
            flags.append(name)
            assert len(flags) <= 3 and not when
            op = FLAGS
        elif what in WORDS:
            op = (WORDS_OF if inside else SKIP) | WORDS[what] << 4
        elif what in ("string", "bytes"):
            op = TEXTS if inside else TEXT
        else:
            op = OBJECTS if inside else OBJECT
        if when:
            word, bit = when.split(".")
            out += bytes([op | IF, flags.index(word) << 5 | int(bit)])
        else:
            out.append(op)
    return bytes(out)


def main():
    types, layer = load(sys.argv[1])
    table = sorted((id, name, operations(params)) for made in reached(types, ROOTS).values() for id, name, params in made)
    assert len({id for id, _, _ in table}) == len(table)
    ops, at = b"", {}
    for one in sorted({o for _, _, o in table}, key=lambda o: (-len(o), o)):  # one can be the end of a longer one
        if one not in ops:
            ops += one
        at[one] = ops.index(one)
    print("/* Made by tools/tl.py from https://core.telegram.org/schema (layer %s): do not edit.\n"
          " * What is inside each object that can stand in %s. */" % (layer, ", ".join(ROOTS)))
    print("#define TG_KINDS %d\nstatic const uint32_t tg_ids[TG_KINDS] = {" % len(table))
    for i in range(0, len(table), 10):
        print("    " + " ".join("0x%08x," % id for id, _, _ in table[i:i + 10]))
    print("};\nstatic const uint16_t tg_at[TG_KINDS] = {")
    for i in range(0, len(table), 20):
        print("    " + " ".join("%d," % at[o] for _, _, o in table[i:i + 20]))
    print("};\nstatic const uint8_t tg_ops[%d] = {" % len(ops))
    for i in range(0, len(ops), 28):
        print("    " + " ".join("%d," % b for b in ops[i:i + 28]))
    print("};")
    print("%d objects, %d bytes" % (len(table), 6 * len(table) + len(ops)), file=sys.stderr)


main()
