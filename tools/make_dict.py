#!/usr/bin/env python3
"""Makes the reader's dictionary (docs/DESIGN.md "Dictionary") from a WordNet database.

    python3 -I tools/make_dict.py OUT_DIR                    (the default: Open English WordNet)
    python3 -I tools/make_dict.py SOURCE OUT_DIR [--name NAME] [--title TITLE]

With OUT_DIR alone it downloads Open English WordNet 2024, the reader's default dictionary
(DEFAULT_URL, checked against DEFAULT_SHA256), and makes that. SOURCE is a WordNet database in the "WNDB" layout (data.noun, index.noun, noun.exc, ... for
noun, verb, adj, adv), as a folder or a .zip: Open English WordNet's WNDB release
(https://en-word.net, CC BY 4.0) or Princeton WordNet 3.0 (WordNet licence). OUT_DIR gets a
StarDict dictionary the reader opens from abs-reader/dict/ on the SD card:

    NAME.ifo, NAME.idx, NAME.dict.dz (dictzip), NAME.syn (irregular forms: ran -> run),
    NAME.rdx (the reader's index of the .idx, so the first lookup needn't build it),
    NAME-LICENSE.txt (the database's licence, which has to travel with it).

Copy all of them to abs-reader/dict/. Only Python's standard library is used, and the
source's text is only read (never run).
"""
import argparse
import hashlib
import io
import os
import re
import struct
import sys
import tempfile
import urllib.request
import zipfile
import zlib

POS = [("noun", "n", "noun"), ("verb", "v", "verb"), ("adj", "a", "adjective"), ("adv", "r", "adverb")]
CHUNK = 58315  # dictzip's usual chunk length
STRIDE = 64  # RD_DICT_STRIDE in main/book/rd_dict.h
# The reader's default dictionary: Open English WordNet 2024's WordNet database (WNDB) zip
DEFAULT_URL = ("https://github.com/globalwordnet/english-wordnet/releases/download/"
               "2024-edition/english-wordnet-2024.zip")
DEFAULT_SHA256 = "12ce54dd051b9420353f6c4ea74b34c736e23c8233d6d0bbd75407526f1fc732"
DEFAULT_TITLE = "Open English WordNet 2024"
MAX_SENSES = 12  # per part of speech: keeps an entry readable on the e-paper panel


class Source:
    """The WNDB files, in a folder or a zip (any folder level inside it)."""

    def __init__(self, path):
        self.zip = None
        self.files = {}
        if os.path.isdir(path):
            for root, _, names in os.walk(path):
                for n in names:
                    self.files.setdefault(n, os.path.join(root, n))
        else:
            self.zip = zipfile.ZipFile(path)
            for n in self.zip.namelist():
                if not n.endswith("/"):
                    self.files.setdefault(n.rsplit("/", 1)[-1], n)

    def has(self, name):
        return name in self.files

    def lines(self, name):
        if name not in self.files:
            return []
        if self.zip:
            data = self.zip.read(self.files[name])
        else:
            with open(self.files[name], "rb") as f:
                data = f.read()
        return data.decode("utf-8", "replace").splitlines()


def stardict_key(word):
    """StarDict's order: g_ascii_strcasecmp, then strcmp (on UTF-8 bytes)."""
    b = word.encode("utf-8")
    return (bytes(c + 32 if 65 <= c <= 90 else c for c in b), b)


def clean_lemma(w):
    w = re.sub(r"\((a|p|ip)\)$", "", w)  # adjective markers
    return w.replace("_", " ")


def split_gloss(gloss):
    """'definition; "example"; "example"' -> definition, [examples]."""
    gloss = gloss.strip()
    examples = re.findall(r'"([^"]*)"', gloss)
    m = re.search(r'[;:]?\s*"', gloss)
    definition = gloss[: m.start()].strip() if m else gloss
    return definition.rstrip(";: "), examples


def read_synsets(src, pos_file):
    """offset -> (words as written, definition, examples)."""
    out = {}
    for line in src.lines("data." + pos_file):
        if not line or line.startswith("  "):
            continue
        head, _, gloss = line.partition(" | ")
        f = head.split()
        try:
            off, n = f[0], int(f[3], 16)
            words = [clean_lemma(f[4 + 2 * i]) for i in range(n)]
        except (IndexError, ValueError):
            continue
        out[off] = (words, *split_gloss(gloss))
    return out


def read_index(src, pos_file):
    """lemma -> synset offsets, most used sense first."""
    out = {}
    for line in src.lines("index." + pos_file):
        if not line or line.startswith("  "):
            continue
        f = line.split()
        try:
            sense_cnt = int(f[2])
            out[clean_lemma(f[0])] = f[-sense_cnt:]
        except (IndexError, ValueError):
            continue
    return out


def licence(src):
    lines = src.lines("LICENSE")
    if lines:
        return "\n".join(lines).strip() + "\n"
    text = []
    for line in src.lines("data.noun"):
        if not line.startswith("  "):
            break
        text.append(re.sub(r"^\s+\d+\s?", "", line).rstrip())
    return "\n".join(text).strip() + "\n"


def entry_text(senses_by_pos):
    parts = []
    for label, senses in senses_by_pos:
        lines = [label]
        for i, (words, definition, examples, lemma) in enumerate(senses[:MAX_SENSES], 1):
            others = [w for w in words if w.lower() != lemma.lower()][:3]
            line = "%d. %s" % (i, definition)
            if others:
                line += " (also %s)" % ", ".join(others)
            lines.append(line)
            if examples:
                lines.append('"%s"' % examples[0])
        if len(senses) > MAX_SENSES:
            lines.append("(%d more)" % (len(senses) - MAX_SENSES))
        parts.append("\n".join(lines))
    return "\n\n".join(parts)


def dictzip(data, name):
    chunks = [data[i : i + CHUNK] for i in range(0, len(data), CHUNK)] or [b""]
    comp, sizes = [], []
    c = zlib.compressobj(9, zlib.DEFLATED, -15)
    for i, ch in enumerate(chunks):
        z = c.compress(ch) + c.flush(zlib.Z_FINISH if i == len(chunks) - 1 else zlib.Z_FULL_FLUSH)
        if len(z) > 0xFFFF:
            raise SystemExit("a dictzip chunk doesn't fit (%d bytes)" % len(z))
        comp.append(z)
        sizes.append(len(z))
    ra = struct.pack("<HHH", 1, CHUNK, len(chunks)) + b"".join(struct.pack("<H", s) for s in sizes)
    extra = b"RA" + struct.pack("<H", len(ra)) + ra
    if len(extra) > 0xFFFF:
        raise SystemExit("too many dictzip chunks")
    head = b"\x1f\x8b\x08" + bytes([4 | 8]) + b"\0\0\0\0" + b"\x02\x03"
    head += struct.pack("<H", len(extra)) + extra + name.encode("utf-8") + b"\0"
    tail = struct.pack("<II", zlib.crc32(data) & 0xFFFFFFFF, len(data) & 0xFFFFFFFF)
    return head + b"".join(comp) + tail


def sparse(records):
    """Offsets of every STRIDE-th record (records are bytes, in order)."""
    out, off = [], 0
    for i, r in enumerate(records):
        if i % STRIDE == 0:
            out.append(off)
        off += len(r)
    return out


def fnv_head(data):
    h = 2166136261
    for b in data[:4096]:
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def rdx(idx_recs, syn_recs):
    idx = b"".join(idx_recs)
    syn = b"".join(syn_recs)
    a, b = sparse(idx_recs), sparse(syn_recs)
    head = b"RDX1" + struct.pack(
        "<8I", STRIDE, len(idx), len(idx_recs), len(syn), len(syn_recs), fnv_head(idx), len(a), len(b)
    )
    return head + b"".join(struct.pack("<I", x) for x in a + b)


def write_stardict(out_dir, name, title, entries, syns, description, licence_text, plain=False):
    """entries: [(headword, text)]; syns: [(form, headword)]. Writes the dictionary files."""
    entries = sorted(entries, key=lambda e: stardict_key(e[0]))
    data = io.BytesIO()
    idx_recs, index_of = [], {}
    for i, (word, text) in enumerate(entries):
        body = text.encode("utf-8")
        idx_recs.append(word.encode("utf-8") + b"\0" + struct.pack(">II", data.tell(), len(body)))
        data.write(body)
        index_of.setdefault(word.lower(), i)
    syn_recs = []
    for form, head in sorted(set(syns), key=lambda s: (stardict_key(s[0]), s[1])):
        i = index_of.get(head.lower())
        if i is not None and form.lower() != head.lower():
            syn_recs.append(form.encode("utf-8") + b"\0" + struct.pack(">I", i))
    os.makedirs(out_dir, exist_ok=True)
    p = lambda ext: os.path.join(out_dir, name + ext)
    raw = data.getvalue()
    if plain:
        with open(p(".dict"), "wb") as f:
            f.write(raw)
    else:
        with open(p(".dict.dz"), "wb") as f:
            f.write(dictzip(raw, name + ".dict"))
    with open(p(".idx"), "wb") as f:
        f.write(b"".join(idx_recs))
    if syn_recs:
        with open(p(".syn"), "wb") as f:
            f.write(b"".join(syn_recs))
    ifo = [
        "StarDict's dict ifo file",
        "version=3.0.0",
        "bookname=" + title,
        "wordcount=%d" % len(idx_recs),
        "idxfilesize=%d" % sum(len(r) for r in idx_recs),
        "sametypesequence=m",
        "description=" + description.replace("\n", " "),
    ]
    if syn_recs:
        ifo.insert(4, "synwordcount=%d" % len(syn_recs))
    with open(p(".ifo"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(ifo) + "\n")
    with open(p(".rdx"), "wb") as f:
        f.write(rdx(idx_recs, syn_recs))
    if licence_text:
        with open(os.path.join(out_dir, name + "-LICENSE.txt"), "w", encoding="utf-8") as f:
            f.write(licence_text)
    return len(idx_recs), len(syn_recs), len(raw)


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def download_default(folder):
    """Fetches DEFAULT_URL into folder and checks it; returns the zip's path."""
    path = os.path.join(folder, "english-wordnet-2024.zip")
    print("downloading %s" % DEFAULT_URL)
    with urllib.request.urlopen(DEFAULT_URL, timeout=120) as r, open(path, "wb") as f:
        while True:
            block = r.read(1 << 20)
            if not block:
                break
            f.write(block)
    got = sha256(path)
    if got != DEFAULT_SHA256:
        sys.exit("the download's SHA-256 is %s, not %s: not using it" % (got, DEFAULT_SHA256))
    return path


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("paths", nargs="+", metavar="[SOURCE] OUT_DIR",
                    help="WNDB folder or .zip, then the output folder; OUT_DIR alone makes "
                         "the default, Open English WordNet 2024 (downloaded)")
    ap.add_argument("--name", default="wordnet", help="file names (default wordnet)")
    ap.add_argument("--title", default=None, help="the name the reader shows")
    ap.add_argument("--plain", action="store_true", help="write a plain .dict (tests)")
    args = ap.parse_args()
    if len(args.paths) > 2:
        ap.error("give OUT_DIR, or SOURCE and OUT_DIR")
    tmp = None
    if len(args.paths) == 1:
        tmp = tempfile.TemporaryDirectory()
        source = download_default(tmp.name)
    else:
        source = args.paths[0]
    args.out_dir = args.paths[-1]
    try:
        make(args, source)
    finally:
        if tmp:
            tmp.cleanup()


def make(args, source):
    src = Source(source)
    if not src.has("data.noun") or not src.has("index.noun"):
        sys.exit("%s isn't a WordNet database (no data.noun/index.noun)" % source)
    lic = licence(src)
    is_oewn = "Open English" in lic
    is_default = os.path.isfile(source) and sha256(source) == DEFAULT_SHA256
    title = args.title or (DEFAULT_TITLE if is_default else
                           "Open English WordNet" if is_oewn else "WordNet")

    senses = {}  # lemma (lower) -> {"as written": str, pos label -> [sense]}
    for pos_file, _, label in POS:
        synsets = read_synsets(src, pos_file)
        for lemma, offs in read_index(src, pos_file).items():
            e = senses.setdefault(lemma.lower(), {"_head": None})
            for off in offs:
                s = synsets.get(off)
                if not s:
                    continue
                words, definition, examples = s
                if e["_head"] is None:
                    e["_head"] = next((w for w in words if w.lower() == lemma.lower()), lemma)
                e.setdefault(label, []).append((words, definition, examples, lemma))
    entries = []
    for low, e in senses.items():
        by_pos = [(label, e[label]) for _, _, label in POS if label in e]
        if by_pos:
            entries.append((e["_head"] or low, entry_text(by_pos)))
    syns = []
    for pos_file, _, _ in POS:
        for line in src.lines(pos_file + ".exc"):
            f = line.split()
            if len(f) >= 2:
                for base in f[1:]:
                    syns.append((clean_lemma(f[0]), clean_lemma(base)))
    desc = "Made by abs-reader's tools/make_dict.py from %s. See %s-LICENSE.txt." % (title, args.name)
    n, ns, size = write_stardict(args.out_dir, args.name, title, entries, syns, desc, lic, args.plain)
    print("%s: %d words, %d other forms, %d KB of text" % (title, n, ns, size // 1024))
    if src.zip:
        src.zip.close()


if __name__ == "__main__":
    main()
