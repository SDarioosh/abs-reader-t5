#!/usr/bin/env python3
"""Test dictionaries for test_dict.c (made-up definitions), written into OUT_DIR:

  wn/       a small WordNet database run through tools/make_dict.py (dictzip, .syn, .rdx),
            plus words.txt: every headword, for the exhaustive lookup test
  wn_small/ the same entries in 400-byte dictzip chunks (entries across chunk boundaries)
  plain/    the same as a plain .dict with no .rdx (built on first open)
  stale/    wn's files with an .rdx made for another dictionary (rebuilt)
  html/     sametypesequence=h: tags, entities, line breaks
  multi/    no sametypesequence, 64-bit offsets: phonetic + text fields, a binary field
  long/     one entry of 12 KB (cut to the buffer)
  intl/     Polish, Russian, Greek and French headwords (capitals beyond Latin-1)
  unsorted/ an .idx out of order
  gzip/     a .dict.dz that is plain gzip, not dictzip
  empty/    no .ifo at all
"""
import gzip
import os
import random
import shutil
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.join(HERE, "..", "..", "tools")
sys.path.insert(0, TOOLS)
import make_dict  # noqa: E402

# (pos file, lemma as written, [(definition, example)], other synset words)
WORDS = [
    ("noun", "house", [("a building where people live", "a house by the sea"), ("a family line", "")], []),
    ("verb", "house", [("to give a place to live", "they housed the guests")], []),
    ("noun", "run", [("a fast pace on foot", "a morning run")], ["running"]),
    ("verb", "run", [("to move fast on foot", "")], []),
    ("noun", "running", [("the sport of running fast", "")], []),
    ("noun", "leaf", [("the flat green part of a plant", "")], ["foliage"]),
    ("noun", "leave", [("time off from work", "")], []),
    ("verb", "leave", [("to go away from a place", "")], []),
    ("verb", "see", [("to notice with the eyes", "")], []),
    ("noun", "saw", [("a tool with a toothed blade", "")], []),
    ("noun", "goose", [("a large water bird", "")], []),
    ("adj", "well-known", [("known by many people", "")], []),
    ("noun", "ice cream", [("a frozen sweet", "")], []),
    ("adj", "fine", [("very good", "")], []),
    ("noun", "fin", [("a thin part of a fish", "")], []),
    ("adj", "big", [("large in size", "")], []),
    ("verb", "stop", [("to come to an end", "")], []),
    ("verb", "carry", [("to hold while moving", "")], []),
    ("adj", "happy", [("feeling glad", "")], []),
    ("noun", "John", [("a man's name", "")], []),
    ("noun", "Paris", [("a city in France", "")], []),
    ("noun", "child", [("a young person", "")], []),
    ("noun", "mouse", [("a small animal", "")], []),
    ("noun", "box", [("a container", "")], []),
    ("noun", "a", [("the first letter", "")], []),
    ("noun", "oeuvre", [("the works of an artist", "")], []),
    ("noun", "encyclopaedia", [("a book of facts on many subjects", "")], []),
    ("noun", "caf\u00e9", [("a small restaurant", "")], []),
]
EXC = {
    "noun": [("leaves", "leaf leave"), ("geese", "goose"), ("mice", "mouse"), ("children", "child")],
    "verb": [("ran", "run"), ("saw", "see"), ("left", "leave")],
    "adj": [("bigger", "big"), ("finest", "fine")],
}


def wndb(dirpath):
    """A WNDB folder for WORDS, with filler words so the index has many sparse samples."""
    os.makedirs(dirpath, exist_ok=True)
    rng = random.Random(7)
    words = list(WORDS)
    seen = {w[1].lower() for w in words}
    while len(words) < 600:
        w = "".join(rng.choice("abcdefghijklmnopqrstuvwxyz") for _ in range(rng.randint(3, 9)))
        if w in seen:
            continue
        seen.add(w)
        words.append(("noun", w, [("filler word number %d" % len(words), "")], []))
    header = "  1 Test database, made-up definitions; free to use.  \n"
    for pos_file, ss in (("noun", "n"), ("verb", "v"), ("adj", "a"), ("adv", "r")):
        data, index, off = [], {}, len(header.encode())
        for p, lemma, senses, others in words:
            if p != pos_file:
                continue
            for definition, example in senses:
                ws = [lemma] + others
                gloss = definition + ('; "%s"' % example if example else "")
                f = " ".join("%s 0" % w.replace(" ", "_") for w in ws)
                line = "%08d 03 %s %02x %s 000 | %s  \n" % (off, ss, len(ws), f, gloss)
                data.append(line)
                index.setdefault(lemma.lower(), []).append("%08d" % off)
                off += len(line.encode())
        with open(os.path.join(dirpath, "data." + pos_file), "w", encoding="utf-8", newline="") as f:
            f.write(header + "".join(data))
        with open(os.path.join(dirpath, "index." + pos_file), "w", encoding="utf-8", newline="") as f:
            f.write(header)
            for lemma in sorted(index):
                offs = index[lemma]
                f.write("%s %s %d 0 %d 0 %s  \n" % (lemma.replace(" ", "_"), ss, len(offs), len(offs), " ".join(offs)))
        with open(os.path.join(dirpath, pos_file + ".exc"), "w", encoding="utf-8") as f:
            for a, b in EXC.get(pos_file, []):
                f.write("%s %s\n" % (a, b))
    with open(os.path.join(dirpath, "LICENSE"), "w") as f:
        f.write("Test database: free to use.\n")
    return words


def ifo(path, name, count, idx_size, extra):
    with open(path, "w", newline="\n") as f:
        f.write("StarDict's dict ifo file\nversion=2.4.2\nbookname=%s\nwordcount=%d\nidxfilesize=%d\n%s"
                % (name, count, idx_size, extra))


def raw_dict(d, name, entries, off64=False, sequence="m", plain=True):
    """entries: [(word, data bytes)] in order as given (sorted unless the test wants otherwise)."""
    os.makedirs(d, exist_ok=True)
    idx, data = b"", b""
    for w, body in entries:
        if off64:
            idx += w.encode() + b"\0" + struct.pack(">QI", len(data), len(body))
        else:
            idx += w.encode() + b"\0" + struct.pack(">II", len(data), len(body))
        data += body
    with open(os.path.join(d, name + ".idx"), "wb") as f:
        f.write(idx)
    if plain:
        with open(os.path.join(d, name + ".dict"), "wb") as f:
            f.write(data)
    else:
        with open(os.path.join(d, name + ".dict.dz"), "wb") as f:
            f.write(gzip.compress(data))
    extra = ("sametypesequence=%s\n" % sequence if sequence else "") + ("idxoffsetbits=64\n" if off64 else "")
    ifo(os.path.join(d, name + ".ifo"), name.title(), len(entries), len(idx), extra)


def main():
    out = sys.argv[1]
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)
    src = os.path.join(out, "wndb")
    words = wndb(src)
    tool = os.path.join(TOOLS, "make_dict.py")
    run = lambda *a: subprocess.run([sys.executable, "-I", tool, src] + list(a), check=True, stdout=subprocess.DEVNULL)
    run(os.path.join(out, "wn"), "--name", "mini", "--title", "Mini WordNet")
    run(os.path.join(out, "plain"), "--name", "mini", "--plain")
    os.remove(os.path.join(out, "plain", "mini.rdx"))
    make_dict.CHUNK = 400
    run_small = os.path.join(out, "wn_small")
    # make_dict's main reads CHUNK at call time: run it in-process for the small chunks
    argv = sys.argv
    sys.argv = ["make_dict.py", src, run_small, "--name", "mini"]
    import contextlib, io
    with contextlib.redirect_stdout(io.StringIO()):
        make_dict.main()
    sys.argv = argv
    make_dict.CHUNK = 58315
    with open(os.path.join(out, "wn", "words.txt"), "w", encoding="utf-8") as f:
        for w in sorted({x[1] for x in words}):
            f.write(w + "\n")
    # stale: wn's files, plain's .rdx would not match; use a .rdx of a different dictionary
    stale = os.path.join(out, "stale")
    shutil.copytree(os.path.join(out, "wn"), stale)
    with open(os.path.join(stale, "mini.rdx"), "r+b") as f:
        f.seek(24)
        f.write(b"\x01\x02\x03\x04")  # the fnv of another .idx
    raw_dict(os.path.join(out, "html"), "html", [
        ("alpha", b"<b>al\xc2\xb7pha</b> <i>noun</i><br>the first letter &amp; more&nbsp;text<p>Second &lt;para&gt;</p>"
                  b"<ul><li>one</li><li>two</li></ul><script>var x=1;</script>&#8212;end &#x263A;"),
        ("beta", b"plain  \n  spaced    text"),
    ], sequence="h")
    m_entry = b"t" + b"\xcb\x88h\xc9\x9bl\xc9\x99u\0" + b"m" + b"a greeting\0" + b"W" + struct.pack(">I", 5) + b"\x00\x01\x02\x03\x04" + b"m" + b"said on meeting\0"
    raw_dict(os.path.join(out, "multi"), "multi", [("hello", m_entry)], off64=True, sequence="")
    raw_dict(os.path.join(out, "long"), "long", [("long", ("word " * 2400).encode() + "\u00e9t\u00e9".encode())])
    intl = [("\u0142\u0105ka", "a meadow"), ("\u0441\u043b\u043e\u0432\u043e", "a word"),
            ("\u0451\u043b\u043a\u0430", "a fir tree"), ("\u03bb\u03cc\u03b3\u03bf\u03c2", "speech, reason"),
            ("\u0153uvre", "the works of an artist")]
    raw_dict(os.path.join(out, "intl"), "intl",
             sorted(((w, d.encode()) for w, d in intl), key=lambda e: make_dict.stardict_key(e[0])))
    raw_dict(os.path.join(out, "unsorted"), "unsorted", [("zebra", b"z"), ("apple", b"a")] * 40)
    raw_dict(os.path.join(out, "gzip"), "gz", [("apple", b"a fruit")], plain=False)
    os.makedirs(os.path.join(out, "empty"))
    with open(os.path.join(out, "empty", "readme.txt"), "w") as f:
        f.write("no dictionary here\n")
    with open(os.path.join(out, "stamp"), "w") as f:
        f.write("ok\n")


if __name__ == "__main__":
    main()
