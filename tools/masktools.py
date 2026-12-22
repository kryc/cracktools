#!/usr/bin/env python3
"""Tools for working with Hashcat masks."""
import argparse
from collections import Counter, defaultdict
from contextlib import ExitStack, contextmanager
import io
from itertools import product
from math import prod
import logging
import os
import re
import stat
import sys
import tempfile
import unittest
from unittest.mock import patch

MASK_REGEX = re.compile(r'^(\??a|\??b|\??d|\??l|\??u|\??s)+$')
HEX_WORD_REGEX = re.compile(rb'\$HEX\[(?:[0-9a-fA-F]{2})+\]')
KEYSPACE_MAX = (1 << 128) - 1
BUILTIN_CHARSETS = {
    b'?l': frozenset(range(97, 123)),
    b'?u': frozenset(range(65, 91)),
    b'?d': frozenset(range(48, 58)),
    b'?s': frozenset(set(range(32, 127)) - set(range(97, 123))
                     - set(range(65, 91)) - set(range(48, 58))),
    b'?a': frozenset(range(32, 127)),
    b'?b': frozenset(range(256)),
    b'?h': frozenset(b'0123456789abcdef'),
    b'?H': frozenset(b'0123456789ABCDEF'),
}


@contextmanager
def output_file(path):
    if path is None:
        yield sys.stdout.buffer
        return
    destination = os.path.realpath(path)
    mode = None
    try:
        info = os.stat(destination)
    except FileNotFoundError:
        pass
    else:
        if not stat.S_ISREG(info.st_mode):
            raise ValueError("output must be a regular file")
        mode = stat.S_IMODE(info.st_mode)
    with tempfile.NamedTemporaryFile(
        mode='wb', dir=os.path.dirname(destination), prefix='.masktools-', delete=False,
    ) as temporary:
        temporary_path = temporary.name
        try:
            if mode is not None:
                os.fchmod(temporary.fileno(), mode)
            yield temporary
            temporary.close()
            os.replace(temporary_path, destination)
        finally:
            if os.path.exists(temporary_path):
                os.unlink(temporary_path)


def nonnegative_int(value: str) -> int:
    if not re.fullmatch(r'[0-9]+', value):
        raise argparse.ArgumentTypeError("expected a non-negative integer")
    return int(value)


def calculate_keyspace(mask: str) -> int:
    if re.fullmatch(r'[ludsbahH]+', mask):
        mask = ''.join('?' + char for char in mask)
    if re.fullmatch(r'(?:\?[ludsbahH])*', mask):
        return prod(len(BUILTIN_CHARSETS[mask[index:index + 2].encode('ascii')])
                    for index in range(0, len(mask), 2))
    return positions_keyspace(mask_positions(mask.encode('utf-8')))


def keyspace_limit(value: str) -> int:
    if re.fullmatch(r'[0-9]+', value):
        return int(value)
    if re.fullmatch(r'(?:\??[ludsbahH])+', value):
        return calculate_keyspace(''.join('?' + char for char in value.replace('?', '')))
    raise argparse.ArgumentTypeError("expected a non-negative integer or a built-in charset mask")


def get_mask(word: bytes) -> str:
    mask = []
    for char in word:
        if 97 <= char <= 122:
            mask.append('?l')
        elif 65 <= char <= 90:
            mask.append('?u')
        elif 48 <= char <= 57:
            mask.append('?d')
        elif 32 <= char <= 126:
            mask.append('?s')
        else:
            mask.append('?b')
    return ''.join(mask)


def open_input(stack, path, *, binary=True):
    if path in (None, '-'):
        return (sys.stdin.buffer if binary else sys.stdin), '<stdin>'
    return stack.enter_context(open(path, 'rb' if binary else 'r')), path


def generate(args):
    with ExitStack() as stack:
        source, _ = open_input(stack, args.input_file)
        counts = Counter()
        rejected = set()
        limit = min(args.ks_max, KEYSPACE_MAX)
        for line in source:
            word = line.removesuffix(b'\n')
            if HEX_WORD_REGEX.fullmatch(word):
                word = bytes.fromhex(word[5:-1].decode('ascii'))
            if len(word) < args.min or (args.max is not None and len(word) > args.max):
                continue
            mask = get_mask(word)
            if (args.ascii and '?b' in mask) or mask in rejected:
                continue
            if mask not in counts and calculate_keyspace(mask) > limit:
                rejected.add(mask)
                continue
            counts[mask] += 1
        destination = stack.enter_context(output_file(args.output))
        for mask, count in counts.most_common():
            line = f"{mask} {count}" if args.counts else mask
            destination.write(line.encode('ascii') + b'\n')


def split_mask_fields(line: bytes) -> list[bytes]:
    fields = []
    field = bytearray()
    escaped = False
    for char in line:
        if escaped:
            field.append(char)
            escaped = False
        elif char == ord('\\'):
            escaped = True
        elif char == ord(','):
            fields.append(bytes(field))
            field.clear()
        else:
            field.append(char)
    if escaped:
        raise ValueError("trailing escape in mask line")
    fields.append(bytes(field))
    if len(fields) > 9:
        raise ValueError("a mask line supports at most eight custom charsets")
    return fields


def mask_tokens(field: bytes) -> list[bytes]:
    tokens = []
    index = 0
    while index < len(field):
        size = 1
        if field[index] == ord('?'):
            if index + 1 == len(field) or field[index + 1] not in b'ludshaHb12345678?':
                raise ValueError(f"invalid mask token at byte {index + 1}")
            size = 2
        tokens.append(field[index:index + size])
        index += size
    return tokens


def component_tokens(token: bytes, charsets: dict[bytes, tuple[bytes, ...]]) -> tuple[bytes, ...]:
    if len(token) == 2 and token[1] in b'12345678':
        if token not in charsets or not charsets[token]:
            raise ValueError(f"undefined or empty custom charset {token.decode('ascii')}")
        return charsets[token]
    return (token,)


def mask_positions(line: bytes):
    fields = split_mask_fields(line)
    if not fields[-1]:
        raise ValueError("mask cannot be empty")
    charsets = {}
    for index, field in enumerate(fields[:-1], 1):
        components = []
        for token in mask_tokens(field):
            components.extend(component_tokens(token, charsets))
        charsets[f'?{index}'.encode('ascii')] = tuple(dict.fromkeys(components))
    return tuple(component_tokens(token, charsets) for token in mask_tokens(fields[-1]))


def escape_mask_field(field: bytes) -> bytes:
    field = field.replace(b'\\', b'\\\\').replace(b',', b'\\,')
    return b'\\' + field if field.startswith(b'#') else field


def positions_keyspace(positions) -> int:
    def token_bytes(token):
        if token in BUILTIN_CHARSETS:
            return BUILTIN_CHARSETS[token]
        return {ord('?')} if token == b'??' else set(token)
    return prod(len(set().union(*(token_bytes(token) for token in position)))
                for position in positions)


def expand_mask(line: bytes):
    positions = mask_positions(line)
    for combination in product(*positions):
        yield escape_mask_field(b''.join(combination))


def expanded_masks(source, source_name):
    for line, _, positions in mask_records(source, source_name):
        for combination in product(*positions):
            yield escape_mask_field(b''.join(combination))


def counted_line(line, count):
    return line + (f" {count}".encode('ascii') if count is not None else b'') + b'\n'


def add_count(previous, count):
    if previous is None and count is None:
        return None
    return (1 if previous is None else previous) + (1 if count is None else count)


def expand_mask_string(mask: str):
    if '\n' in mask or '\r' in mask:
        raise ValueError("a direct mask must contain a single line")
    yield from expanded_masks([mask.encode('utf-8')], '<mask>')


def expand(args):
    with ExitStack() as stack:
        if args.mask is not None:
            if '\n' in args.mask or '\r' in args.mask:
                raise ValueError("a direct mask must contain a single line")
            source = [args.mask.encode('utf-8')]
            source_name = '<mask>'
        else:
            source, source_name = open_input(stack, args.input)
        if args.input not in (None, '-') and args.output is not None and os.path.exists(args.output):
            if os.path.samefile(args.input, args.output):
                raise ValueError("input and output files must be different")
        destination = stack.enter_context(output_file(args.output))
        total = 0
        for line, count, positions in mask_records(source, source_name):
            total += prod(map(len, positions))
            if args.max_expansions is not None and total > args.max_expansions:
                raise ValueError(f"expansion would exceed --max-expansions {args.max_expansions}")
            if not args.preview:
                for combination in product(*positions):
                    destination.write(counted_line(escape_mask_field(b''.join(combination)), count))
        if args.preview:
            destination.write(f"Component masks: {total}\n".encode('ascii'))


def iter_mask_file(input_file: str):
    with open(input_file, 'rb') as source:
        yield from expanded_masks(source, input_file)


def mask_set_operation(args):
    def entries(source, name):
        for _, count, positions in mask_records(source, name):
            for combination in product(*positions):
                yield escape_mask_field(b''.join(combination)), count
    with ExitStack() as stack:
        result = {}
        for mask, count in entries(*open_input(stack, args.input_file)):
            result[mask] = add_count(result[mask], count) if mask in result else count
        if args.mask is not None:
            if '\n' in args.mask or '\r' in args.mask:
                raise ValueError("a direct mask must contain a single line")
            source, name = [args.mask.encode('utf-8')], '<mask>'
        else:
            source, name = open_input(stack, args.other_file)
        matches = set()
        for mask, count in entries(source, name):
            if args.command == 'diff':
                result.pop(mask, None)
            elif args.command == 'intersect':
                if mask in result:
                    matches.add(mask)
            else:
                result[mask] = add_count(result[mask], count) if mask in result else count
        if args.command == 'intersect':
            result = {mask: count for mask, count in result.items() if mask in matches}
    with output_file(args.output) as destination:
        for mask, count in result.items():
            destination.write(counted_line(mask, count))


def mask_records(source, source_name, counted=False):
    for line_number, line in enumerate(source, 1):
        line = line.removesuffix(b'\n').removesuffix(b'\r')
        if not line or line.startswith(b'#'):
            continue
        try:
            count = None
            match = re.fullmatch(rb'(.+?)[ \t]+([0-9]+)[ \t]*', line)
            if counted or match:
                if match:
                    line, count_text = match.groups()
                else:
                    line, count_text = line.rsplit(None, 1)
                count = nonnegative_int(count_text.decode('ascii'))
                if count == 0:
                    raise ValueError("count must be positive")
            yield line, count, mask_positions(line)
        except (ValueError, argparse.ArgumentTypeError) as error:
            raise ValueError(f"{source_name}:{line_number}: {error}") from error


@contextmanager
def input_records(args):
    with ExitStack() as stack:
        source, name = open_input(stack, args.input_file)
        yield mask_records(source, name, getattr(args, 'counts', False))


def stats(args):
    with input_records(args) as records:
        masks = {}
        counts = {}
        for line, count, positions in records:
            masks[line] = positions
            counts[line] = add_count(counts[line], count) if line in counts else count
    lengths = Counter(len(positions) for positions in masks.values())
    with output_file(args.output) as destination:
        def write(text):
            destination.write(text.encode('ascii') + b'\n')
        write(f"Masks: {len(masks)}")
        write("Lengths (bytes):")
        for length, count in sorted(lengths.items()):
            write(f"  {length}: {count}")
        write(f"Total keyspace (overlaps not removed): {sum(map(positions_keyspace, masks.values()))}")
        counted = any(count is not None for count in counts.values())
        write("mask\tlength\tkeyspace\tcomponent_masks" + ("\tcount" if counted else ""))
        for line, positions in sorted(masks.items()):
            destination.write(line + f"\t{len(positions)}\t{positions_keyspace(positions)}"
                              f"\t{prod(map(len, positions))}".encode('ascii')
                              + (f"\t{counts[line] if counts[line] is not None else 1}".encode('ascii')
                                 if counted else b'') + b'\n')


def charset_classes(value):
    classes = value.replace('?', '')
    if not classes or any(('?' + char).encode('ascii', errors='replace') not in BUILTIN_CHARSETS
                          for char in classes):
        raise argparse.ArgumentTypeError("expected built-in charset names such as b or ?l?u")
    return {('?' + char).encode('ascii') for char in classes}


def filter_masks(args):
    with input_records(args) as records, output_file(args.output) as destination:
        for line, count, positions in records:
            length = len(positions)
            if length < args.min or (args.max is not None and length > args.max):
                continue
            classes = {token for position in positions for token in position if token in BUILTIN_CHARSETS}
            if not args.require <= classes or args.exclude & classes:
                continue
            keyspace = positions_keyspace(positions)
            if keyspace < args.ks_min or (args.ks_max is not None and keyspace > args.ks_max):
                continue
            destination.write(counted_line(line, count))


def sort_masks(args):
    with input_records(args) as records:
        counts = Counter()
        count_metadata = {}
        positions_by_mask = {}
        for line, count, positions in records:
            counts[line] += count if count is not None else 1
            count_metadata[line] = (add_count(count_metadata[line], count)
                                    if line in count_metadata else count)
            positions_by_mask[line] = positions
    def sort_key(line):
        if args.by == 'frequency':
            return counts[line]
        if args.by == 'length':
            return len(positions_by_mask[line])
        return positions_keyspace(positions_by_mask[line])
    ordered = sorted(sorted(counts), key=sort_key,
                     reverse=args.reverse != (args.by == 'frequency'))
    with output_file(args.output) as destination:
        for line in ordered:
            destination.write(counted_line(line, counts[line] if args.counts else count_metadata[line]))


def box_key(box):
    return tuple(tuple(sorted(position)) for position in box)


def serialize_box(box):
    charsets = {}
    mask = []
    for position in box:
        tokens = tuple(sorted(position))
        if len(tokens) == 1:
            mask.append(tokens[0])
        else:
            if tokens not in charsets:
                charsets[tokens] = f'?{len(charsets) + 1}'.encode('ascii')
            mask.append(charsets[tokens])
    if len(charsets) > 8:
        return None
    fields = [b''.join(tokens) for tokens in charsets] + [b''.join(mask)]
    return b','.join(map(escape_mask_field, fields))


def greedy_compact(cells):
    boxes = {tuple(frozenset([token]) for token in cell) for cell in cells}
    changed = True
    while changed:
        changed = False
        for index in range(len(next(iter(boxes), ()))):
            groups = defaultdict(list)
            for box in sorted(boxes, key=box_key):
                groups[box[:index] + box[index + 1:]].append(box)
            for group in groups.values():
                merged = list(group[0])
                merged[index] = frozenset().union(*(box[index] for box in group))
                merged = tuple(merged)
                if len(group) > 1 and serialize_box(merged) is not None:
                    boxes.difference_update(group)
                    boxes.add(merged)
                    changed = True
    return boxes


def optimal_compact(cells):
    # Enumerate lossless token rectangles, then solve exact minimum set cover.
    boxes = {tuple(frozenset([token]) for token in cell) for cell in cells}
    pending = list(boxes)
    alphabets = [set(cell[index] for cell in cells) for index in range(len(next(iter(cells))))]
    while pending:
        box = pending.pop()
        for index, alphabet in enumerate(alphabets):
            for token in sorted(alphabet - box[index]):
                candidate = box[:index] + (box[index] | {token},) + box[index + 1:]
                if candidate not in boxes and all(cell in cells for cell in product(*candidate)):
                    boxes.add(candidate)
                    pending.append(candidate)
    candidates = [(box, frozenset(product(*box))) for box in sorted(boxes, key=box_key)
                  if serialize_box(box) is not None]
    covering = defaultdict(list)
    for index, (_, covered) in enumerate(candidates):
        for cell in covered:
            covering[cell].append(index)
    best = list(greedy_compact(cells))
    visited = {}
    def search(remaining, chosen):
        nonlocal best
        if not remaining:
            best = [candidates[index][0] for index in chosen]
            return
        if len(chosen) >= len(best) or visited.get(remaining, len(best)) <= len(chosen):
            return
        visited[remaining] = len(chosen)
        cell = min(remaining, key=lambda item: (len(covering[item]), item))
        choices = sorted(covering[cell], key=lambda index: (-len(candidates[index][1] & remaining), index))
        for index in choices:
            search(remaining - candidates[index][1], chosen + [index])
    search(frozenset(cells), [])
    return best


def compact(args):
    by_length = defaultdict(dict)
    source_counts = {}
    with input_records(args) as records:
        for index, (_, count, positions) in enumerate(records):
            source_counts[index] = count
            for cell in product(*positions):
                by_length[len(positions)].setdefault(cell, set()).add(index)
    result = []
    for cells in by_length.values():
        boxes = optimal_compact(cells) if args.optimal else greedy_compact(cells)
        for box in boxes:
            contributors = set().union(*(cells[cell] for cell in product(*box)))
            count = (sum(source_counts[index] if source_counts[index] is not None else 1
                         for index in contributors)
                     if any(source_counts[index] is not None for index in contributors) else None)
            result.append((min(contributors), serialize_box(box), count))
    result.sort()
    if args.sort_by_count:
        result.sort(key=lambda entry: entry[2] or 0, reverse=True)
    with output_file(args.output) as destination:
        for _, line, count in result:
            destination.write(counted_line(line, count))


def get_counts(input_file) -> dict:
    counts = {}
    with ExitStack() as stack:
        file, source_name = open_input(stack, input_file, binary=False)
        for line_number, line in enumerate(file, 1):
            try:
                mask, count_text = line.split()
                count = nonnegative_int(count_text)
                if count == 0:
                    raise ValueError("count must be positive")
            except (ValueError, argparse.ArgumentTypeError) as error:
                raise ValueError(f"{source_name}:{line_number}: expected <mask> <positive count>: {error}") from error
            if not MASK_REGEX.match(mask):
                logging.warning(f"{source_name}:{line_number}: Skipping invalid mask: {mask}")
                continue
            mask = mask.replace('?', '')
            for index, maskchar in enumerate(mask):
                if index not in counts:
                    counts[index] = {}
                if maskchar not in counts[index]:
                    counts[index][maskchar] = 0
                counts[index][maskchar] += count
    return counts


def get_percentages(counts) -> dict:
    percentages = {}
    for index, chars in counts.items():
        total = sum(chars.values())
        percentages[index] = {char: (count / total) * 100 for char, count in chars.items()}
    return percentages


def analyse(input_file):
    percentages = get_percentages(get_counts(input_file))
    for index, chars in percentages.items():
        print(f"{index}: ", end='')
        classes = ('l', 'u', 'd', 's') + tuple(char for char in ('a', 'b') if char in chars)
        for char in classes:
            percent = chars.get(char, 0)
            print(f" {char}: {percent:.1f}%", end='')
        print()


class MaskToolsTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix='masktools-test-')
        self.addCleanup(self.directory.cleanup)
        self.root = self.directory.name

    def file(self, name, data):
        path = os.path.join(self.root, name)
        with open(path, 'wb') as stream:
            stream.write(data)
        return path

    def invoke(self, arguments, data=b''):
        output = io.BytesIO()
        stdout = io.TextIOWrapper(output, encoding='utf-8')
        with patch.object(sys, 'stdin', io.TextIOWrapper(io.BytesIO(data), encoding='utf-8')), \
             patch.object(sys, 'stdout', stdout), patch.object(sys, 'stderr', io.StringIO()):
            main(arguments)
            stdout.flush()
            return output.getvalue()

    def test_generate_bytes_hex_counts_and_limits(self):
        data = b'caf\xc3\xa9\n$HEX[636166c3a9]\nabc\n'
        self.assertEqual(self.invoke(['generate', '-c'], data),
                         b'?l?l?l?b?b 2\n?l?l?l 1\n')
        self.assertEqual(self.invoke(['hcmaskgen', '-l', '3'], data), b'?l?l?l\n')
        self.assertEqual(self.invoke(['generate', '-K', '32'], b'!\n'), b'')
        self.assertEqual(self.invoke(['generate', '-K', '?s'], b'!\n'), b'?s\n')
        self.assertEqual(self.invoke(['generate'], b'\xff' * 16 + b'\n'), b'')

    def test_generate_checks_each_distinct_keyspace_once(self):
        with patch(__name__ + '.calculate_keyspace', wraps=calculate_keyspace) as calculate:
            self.invoke(['generate', '-K', '1000'], b'ab\ncd\nabc\ndef\n')
            self.assertEqual(calculate.call_count, 2)

    def test_generate_ascii_skips_nonprintable_and_nonascii_words(self):
        data = (b'abc\n$HEX[616263]\ncaf\xc3\xa9\n$HEX[636166c3a9]\n'
                b'A1!\n$HEX[00]\n$HEX[09]\n$HEX[0a]\n$HEX[0d]\n$HEX[7f]\n$HEX[ff]\n')
        for command in ('generate', 'hcmaskgen'):
            with self.subTest(command=command):
                self.assertEqual(self.invoke([command, '--ascii', '-c'], data),
                                 b'?l?l?l 2\n?u?d?s 1\n')
        all_bytes = b''.join(f'$HEX[{byte:02x}]\n'.encode('ascii') for byte in range(256))
        self.assertEqual(self.invoke(['generate', '--ascii', '-c'], all_bytes),
                         b'?s 33\n?u 26\n?l 26\n?d 10\n')
        self.assertEqual(self.invoke(['generate', '--ascii'], b'\xff\n$HEX[00]\n'), b'')
        self.assertEqual(self.invoke(['generate', '-c'], b'\xff\n$HEX[00]\n'), b'?b 2\n')

    def test_keyspace_unions_literals_and_builtins(self):
        self.assertEqual(calculate_keyspace('?s'), 33)
        self.assertEqual(calculate_keyspace('?b?b'), 65536)
        self.assertEqual(calculate_keyspace('fixed??'), 1)
        self.assertEqual(calculate_keyspace('?a?b?h?H'), 95 * 256 * 16 * 16)
        self.assertEqual(calculate_keyspace('?l?la,?1'), 26)
        self.assertEqual(calculate_keyspace('?dabcdef,?1'), 16)

    def test_expand_escapes_nested_charsets_and_bytes(self):
        self.assertEqual(self.invoke(['expand', '?l?b,?1?1']),
                         b'?l?l\n?l?b\n?b?l\n?b?b\n')
        self.assertEqual(self.invoke(['expand', '?l?u,?1?d,?2']), b'?l\n?u\n?d\n')
        self.assertEqual(self.invoke(['expand'], b'#comment\r\n\r\n\\#a\\,??\\\\\r\n'),
                         b'\\#a\\,??\\\\\n')
        self.assertEqual(self.invoke(['expand'], b'\xffa,?1\n'), b'\xff\na\n')

    def test_expansion_preview_and_global_limit(self):
        mask = '?l?u,' + '?1' * 80
        self.assertEqual(self.invoke(['expand', mask, '--preview']),
                         f"Component masks: {2**80}\n".encode('ascii'))
        self.assertEqual(self.invoke(['expand', '?l?u,?1', '--max-expansions', '2']), b'?l\n?u\n')
        with self.assertRaises(SystemExit):
            self.invoke(['expand', '--max-expansions', '2'], b'?l?u,?1\n?d\n')
        with self.assertRaises(SystemExit):
            self.invoke(['expand', mask, '--preview', '--max-expansions', '10'])

    def test_atomic_output_cleanup_permissions_and_symlinks(self):
        output = self.file('output', b'original\n')
        os.chmod(output, 0o640)
        source = self.file('source', b'?l\n?1\n')
        with self.assertRaises(SystemExit):
            self.invoke(['expand', '-i', source, '-o', output])
        with open(output, 'rb') as stream:
            self.assertEqual(stream.read(), b'original\n')
        self.assertFalse(any(name.startswith('.masktools-') for name in os.listdir(self.root)))
        link = os.path.join(self.root, 'link')
        os.symlink(output, link)
        self.invoke(['expand', '?b', '-o', link])
        self.assertTrue(os.path.islink(link))
        self.assertEqual(stat.S_IMODE(os.stat(output).st_mode), 0o640)
        with open(output, 'rb') as stream:
            self.assertEqual(stream.read(), b'?b\n')
        with patch.object(os, 'replace', side_effect=OSError('replacement failed')):
            with self.assertRaises(SystemExit):
                self.invoke(['expand', '?l', '-o', output])
        self.assertFalse(any(name.startswith('.masktools-') for name in os.listdir(self.root)))
        with open(output, 'rb') as stream:
            self.assertEqual(stream.read(), b'?b\n')

    def test_set_operations_and_alias(self):
        first = self.file('first', b'?l?u,?1?1\n?l?l\n')
        second = self.file('second', b'?u?u\n?b\n')
        cases = {
            'diff': b'?l?l\n?l?u\n?u?l\n',
            'join': b'?l?l\n?l?u\n?u?l\n?u?u\n?b\n',
            'merge': b'?l?l\n?l?u\n?u?l\n?u?u\n?b\n',
            'intersect': b'?u?u\n',
        }
        for command, expected in cases.items():
            with self.subTest(command=command):
                self.assertEqual(self.invoke([command, first, second]), expected)
        self.assertEqual(self.invoke(['intersect', first, '--mask', '?u?u']), b'?u?u\n')

    def test_set_operations_preserve_order_and_counts(self):
        first = self.file('first', b'?u 5\n?l?d 3\n?b 7\n?u 2\n')
        second = self.file('second', b'?b 1\n?u 9\n?d 4\n?d 2\n')
        self.assertEqual(self.invoke(['diff', first, second]), b'?l?d 3\n')
        self.assertEqual(self.invoke(['intersect', first, second]), b'?u 7\n?b 7\n')
        for command in ('join', 'merge'):
            self.assertEqual(self.invoke([command, first, second]),
                             b'?u 16\n?l?d 3\n?b 8\n?d 6\n')
        self.assertEqual(self.invoke(['diff', first, '--mask', '?u?b,?1 10']), b'?l?d 3\n')
        self.assertEqual(self.invoke(['join', first, '--mask', '?u?d,?1 10']),
                         b'?u 17\n?l?d 3\n?b 7\n?d 10\n')

    def test_set_operations_read_either_operand_from_stdin(self):
        data = b'?u 5\n?l 3\n?d 7\n'
        other_data = b'?l\n?b\n'
        other = self.file('other', other_data)
        first = self.file('first', data)
        union = b'?u 5\n?l 4\n?d 7\n?b\n'
        for command, expected in (('diff', b'?u 5\n?d 7\n'), ('intersect', b'?l 3\n'),
                                  ('join', union), ('merge', union)):
            for operands in ([other], ['-', other], ['--mask', '?l?b,?1'], ['-', '--mask', '?l?b,?1']):
                with self.subTest(command=command, operands=operands):
                    self.assertEqual(self.invoke([command, *operands], data), expected)
            self.assertEqual(self.invoke([command, first, '-'], other_data), expected)
            for operands in ([], ['-'], ['-', '-']):
                with self.subTest(command=command, operands=operands), self.assertRaises(SystemExit) as error:
                    self.invoke([command, *operands])
                self.assertEqual(error.exception.code, 2)

    def test_analyse_and_generate_read_stdin(self):
        counts = b'?l 3\n?d 1\n'
        source = self.file('counts', counts)
        report = self.invoke(['analyse', source])
        self.assertEqual(self.invoke(['analyse'], counts), report)
        self.assertEqual(self.invoke(['analyse', '-'], counts), report)
        for command in ('generate', 'hcmaskgen'):
            self.assertEqual(self.invoke([command, '-c', '-'], b'a\nb\n1\n'), b'?l 2\n?d 1\n')

    def test_count_detection_and_retention_across_list_tools(self):
        data = b'?u?d 5\n?l?d 2\n?u?d 3\n'
        self.assertEqual(self.invoke(['filter'], data), data)
        self.assertEqual(self.invoke(['sort', '--by', 'frequency'], data),
                         b'?u?d 8\n?l?d 2\n')
        self.assertEqual(self.invoke(['expand', '?l?u,?1?d 6']), b'?l?d 6\n?u?d 6\n')
        self.assertEqual(self.invoke(['expand', '--preview'], b'?l?u,?1 8\n'),
                         b'Component masks: 2\n')
        for mode in ([], ['--optimal']):
            self.assertEqual(self.invoke(['compact', *mode], data), b'?l?u,?1?d 10\n')
            self.assertEqual(self.invoke(['compact', *mode], b'?l?u,?1?d 6\n'),
                             b'?l?u,?1?d 6\n')
            self.assertEqual(self.invoke(['compact', *mode], b'?l?u,?1?d 6\n?l?d 2\n'),
                             b'?l?u,?1?d 8\n')
        report = self.invoke(['stats'], data)
        self.assertIn(b'component_masks\tcount\n', report)
        self.assertIn(b'?u?d\t2\t260\t1\t8\n', report)
        self.assertEqual(self.invoke(['filter'], b'?l\t  12 \t\n'), b'?l 12\n')
        self.assertEqual(self.invoke(['filter'], b'literal space \n'), b'literal space \n')
        with self.assertRaises(SystemExit):
            self.invoke(['filter'], b'?l 0\n')

    def test_mixed_counted_and_plain_masks(self):
        first = self.file('first', b'?u\n?l 3\n')
        second = self.file('second', b'?u 4\n?b\n')
        self.assertEqual(self.invoke(['join', first, second]), b'?u 5\n?l 3\n?b\n')
        self.assertEqual(self.invoke(['filter'], b'?u\n?l 3\n'), b'?u\n?l 3\n')

    def test_intersect_validates_trailing_input(self):
        first = self.file('first', b'?l\n')
        second = self.file('second', b'?l\n?1\n')
        with self.assertRaises(SystemExit):
            self.invoke(['intersect', first, second])

    def test_analysis_classes_and_invalid_counts(self):
        source = self.file('counts', b'?a 1\n?b 3\n')
        self.assertIn(b'a: 25.0% b: 75.0%', self.invoke(['analyse', source]))
        for line in (b'?l 0\n', b'?l -1\n', b'?l invalid\n', b'?l\n'):
            with self.subTest(line=line):
                source = self.file('counts', line)
                with self.assertRaisesRegex(ValueError, r':1:'):
                    get_counts(source)

    def test_stats_without_expansion_or_double_counting_charset_members(self):
        report = self.invoke(['stats'], b'?l?la,?1\n?s\n?b?b\n?s\n')
        self.assertIn(b'Masks: 3\n', report)
        self.assertIn(b'Total keyspace (overlaps not removed): 65595\n', report)
        self.assertIn(b'?l?la,?1\t1\t26\t2\n', report)
        self.assertIn(b'?b?b\t2\t65536\t1\n', report)
        self.assertIn(b'Lengths (bytes):\n  1: 2\n  2: 1\n', report)
        huge = b'?l?u,' + b'?1' * 80 + b'\n'
        self.assertIn(str(2**80).encode(), self.invoke(['stats'], huge))

    def test_filter_lengths_keyspaces_and_resolved_classes(self):
        data = b'?l\n?b\n?l?b,?1?d\n?d?d\n'
        self.assertEqual(self.invoke(['filter', '--require', '?b'], data), b'?b\n?l?b,?1?d\n')
        self.assertEqual(self.invoke(['filter', '--exclude', 'b', '--length', '2'], data), b'?d?d\n')
        self.assertEqual(self.invoke(['filter', '--ks-min', '100', '-K', '?b'], data), b'?b\n?d?d\n')
        self.assertEqual(self.invoke(['filter', '--require', 'bd'], data), b'?l?b,?1?d\n')
        for arguments in (['--min', '3', '--max', '1'], ['--ks-min', '10', '-K', '1']):
            with self.assertRaises(SystemExit):
                self.invoke(['filter', *arguments], data)

    def test_sort_keys_frequency_aggregation_and_reverse(self):
        data = b'?b\n?d?d\n?l\n?l\n'
        self.assertEqual(self.invoke(['sort'], data), b'?l\n?d?d\n?b\n')
        self.assertEqual(self.invoke(['sort', '--by', 'length'], data), b'?b\n?l\n?d?d\n')
        self.assertEqual(self.invoke(['sort', '--by', 'frequency'], data), b'?l\n?b\n?d?d\n')
        counted = b'?b 3\n?l 2\n?b 4\n'
        self.assertEqual(self.invoke(['sort', '--by', 'frequency', '-c'], counted), b'?b 7\n?l 2\n')
        self.assertEqual(self.invoke(['sort', '--by', 'frequency', '-c', '--reverse'], counted),
                         b'?l 2\n?b 7\n')
        self.assertEqual(self.invoke(['sort', '--reverse'], data), b'?b\n?d?d\n?l\n')

    def test_compact_is_lossless_for_rectangles_holes_and_escapes(self):
        for data in (b'?l?d\n?u?d\n', b'aa\nab\nba\n', b'\\#a\n\\#b\n\\,a\n',
                     b'?l\n?u?u\n?l?u,?1?1\n', b'\xffa\n\xffb\n', b''):
            for mode in ([], ['--optimal']):
                with self.subTest(data=data, mode=mode):
                    result = self.invoke(['compact', *mode], data)
                    self.assertEqual(set(expanded_masks(result.splitlines(keepends=True), '<result>')),
                                     set(expanded_masks(data.splitlines(keepends=True), '<source>')))
        result = self.invoke(['compact'], b'?l?d\n?u?d\n')
        self.assertEqual(result, b'?l?u,?1?d\n')

    def test_compact_preserves_input_order_and_earliest_merge_position(self):
        cases = (
            (b'?u?u\n?d\n?l?l?l\n?u?u\n', b'?u?u\n?d\n?l?l?l\n'),
            (b'?u?d\n?b?b?b\n?l?d\n?d\n', b'?l?u,?1?d\n?b?b?b\n?d\n'),
            (b'?u?d\n?b?b?b\n?u?d\n?l?d\n', b'?l?u,?1?d\n?b?b?b\n'),
            (b'?b?b?b\n?u?l,?1?d\n?d\n', b'?b?b?b\n?l?u,?1?d\n?d\n'),
        )
        for mode in ([], ['--optimal']):
            for data, expected in cases:
                with self.subTest(mode=mode, data=data):
                    self.assertEqual(self.invoke(['compact', *mode], data), expected)

    def test_compact_sorts_by_merged_count_when_requested(self):
        data = b'?d?d?d?d\n?u?u?u 6\n?u?d 4\n?d 6\n?l?d 4\n'
        expected = b'?l?u,?1?d 8\n?u?u?u 6\n?d 6\n?d?d?d?d\n'
        for mode in ([], ['--optimal']):
            with self.subTest(mode=mode):
                self.assertEqual(self.invoke(['compact', *mode, '--sort-by-count'], data), expected)

    def test_optimal_compaction_matches_brute_force_small_covers(self):
        universe = set(product((b'a', b'b'), (b'0', b'1', b'2')))
        cells_list = sorted(universe)
        for bits in range(1, 1 << len(cells_list)):
            cells = {cell for index, cell in enumerate(cells_list) if bits & (1 << index)}
            rectangles = []
            for left in ({b'a'}, {b'b'}, {b'a', b'b'}):
                for right_bits in range(1, 8):
                    right = {str(index).encode() for index in range(3) if right_bits & (1 << index)}
                    rectangle = frozenset(product(left, right))
                    if rectangle <= cells:
                        rectangles.append(rectangle)
            memo = {frozenset(): 0}
            def minimum(remaining):
                if remaining not in memo:
                    pivot = min(remaining)
                    memo[remaining] = 1 + min(minimum(remaining - rectangle)
                                              for rectangle in rectangles if pivot in rectangle)
                return memo[remaining]
            self.assertEqual(len(optimal_compact(cells)), minimum(frozenset(cells)), cells)

    def test_compact_limits_custom_charset_slots(self):
        box = tuple(frozenset((f'a{index}'.encode(), f'b{index}'.encode())) for index in range(9))
        self.assertIsNone(serialize_box(box))
        shared = tuple(frozenset((b'?l', b'?u')) for _ in range(9))
        line = serialize_box(shared)
        self.assertEqual(line, b'?l?u,' + b'?1' * 9)

    def test_optimal_compaction_improves_on_greedy(self):
        data = b'a0\na2\nb0\nb1\n'
        fast = self.invoke(['compact'], data)
        optimal = self.invoke(['compact', '--optimal'], data)
        self.assertEqual(len(fast.splitlines()), 3)
        self.assertEqual(len(optimal.splitlines()), 2)
        self.assertEqual(set(expanded_masks(optimal.splitlines(keepends=True), '<optimal>')),
                         {b'a0', b'a2', b'b0', b'b1'})

    def test_new_commands_preserve_output_on_invalid_input(self):
        source = self.file('source', b'?l\n?1\n')
        output = self.file('output', b'preserve\n')
        for command in ('stats', 'filter', 'sort', 'compact'):
            with self.subTest(command=command):
                with self.assertRaises(SystemExit):
                    self.invoke([command, source, '-o', output])
                with open(output, 'rb') as stream:
                    self.assertEqual(stream.read(), b'preserve\n')
        self.assertFalse(any(name.startswith('.masktools-') for name in os.listdir(self.root)))

    def test_new_commands_file_input_output_and_empty_input(self):
        source = self.file('source', b'?l\n?u\n')
        for command in ('stats', 'filter', 'sort', 'compact'):
            with self.subTest(command=command):
                expected = self.invoke([command], b'?l\n?u\n')
                output = os.path.join(self.root, command)
                self.assertEqual(self.invoke([command, source, '-o', output]), b'')
                with open(output, 'rb') as stream:
                    self.assertEqual(stream.read(), expected)
                self.assertEqual(self.invoke([command, '-'], b'?l\n?u\n'), expected)
        self.assertEqual(self.invoke(['filter']), b'')
        self.assertEqual(self.invoke(['sort']), b'')
        self.assertEqual(self.invoke(['compact', '--optimal']), b'')
        self.assertIn(b'Masks: 0\n', self.invoke(['stats']))


def run_tests(args):
    result = unittest.TextTestRunner(verbosity=2).run(
        unittest.defaultTestLoader.loadTestsFromTestCase(MaskToolsTests))
    if not result.wasSuccessful():
        raise SystemExit(1)


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Tools for working with Hashcat masks.",
        epilog="Mask-list tools automatically interpret a trailing whitespace-separated positive "
               "integer as a count, including masks with literal spaces. Expanded masks inherit "
               "counts; union, sorting, and compaction sum contributing counts. When combining "
               "counted and uncounted entries, an uncounted entry contributes one.",
    )
    output_parser = argparse.ArgumentParser(add_help=False)
    output_parser.add_argument('-o', '--output', help="Output file (default: stdout).")
    subparsers = parser.add_subparsers(dest='command', required=True)
    analyse_parser = subparsers.add_parser(
        'analyse',
        help="Report weighted character-class percentages by mask position.",
        description="Analyse hcmaskgen output containing one <mask> <count> pair per line.",
    )
    analyse_parser.add_argument('input_file', nargs='?',
                                help="Input hcmaskgen output (default: stdin; '-' also uses stdin).")
    analyse_parser.set_defaults(func=lambda args: analyse(args.input_file))
    generate_parser = subparsers.add_parser(
        'generate',
        aliases=['hcmaskgen'],
        parents=[output_parser],
        help="Generate masks from a wordlist, most frequent first.",
        description="Generate byte-oriented masks from words, decoding $HEX[...] entries. "
                    "Bytes outside printable ASCII become ?b (one position per byte).",
        epilog="Keyspaces use Hashcat charset sizes, including 33 symbols for ?s. "
               "Equal-frequency masks retain their first-seen order.",
    )
    generate_parser.add_argument('input_file', nargs='?',
                                 help="Input wordlist (default: stdin; '-' also uses stdin).")
    generate_parser.add_argument('-m', '--min', type=nonnegative_int, default=0,
                                 help="Minimum word length in bytes.")
    generate_parser.add_argument('-M', '--max', type=nonnegative_int,
                                 help="Maximum word length in bytes.")
    generate_parser.add_argument('-l', '--length', type=nonnegative_int,
                                 help="Exact word length in bytes; overrides --min and --max.")
    generate_parser.add_argument('-K', '--ks-max', type=keyspace_limit, default=KEYSPACE_MAX,
                                 help="Maximum keyspace as an integer or mask (default: 2^128 - 1).")
    generate_parser.add_argument('-c', '--counts', action='store_true',
                                 help="Include each mask's occurrence count.")
    generate_parser.add_argument('--ascii', action='store_true',
                                 help="Skip words containing bytes outside printable ASCII, "
                                     "including decoded $HEX[...] entries; never output ?b.")
    generate_parser.set_defaults(func=generate)
    expand_parser = subparsers.add_parser(
        'expand',
        parents=[output_parser],
        help="Expand custom charsets into component masks.",
        description="Expand inline custom charsets into combinations of tokens and literals, "
                    "leaving built-in charsets unexpanded.",
        epilog=r"Example: masktools.py expand '?l?u,?1?1'",
    )
    expand_input = expand_parser.add_mutually_exclusive_group()
    expand_input.add_argument('mask', nargs='?', help="A single .hcmask-format line.")
    expand_input.add_argument('-i', '--input', help="Input mask file (default: stdin; '-' also uses stdin).")
    expand_parser.add_argument('--preview', action='store_true',
                               help="Count component masks without generating them.")
    expand_parser.add_argument('--max-expansions', type=nonnegative_int,
                               help="Reject input exceeding this total number of component masks.")
    expand_parser.set_defaults(func=expand)
    for name, aliases, description in (
        ('diff', [], "Output masks in the first input but not the second."),
        ('join', ['merge'], "Output the union of both inputs."),
        ('intersect', [], "Output masks common to both inputs."),
    ):
        operation_parser = subparsers.add_parser(
            name,
            aliases=aliases,
            parents=[output_parser],
            help=description,
            description=description + " Custom charsets are expanded before comparison; "
                        "output is duplicate-free and follows first-input order. "
                        "Union appends new second-input masks. Counts are detected automatically.",
        )
        operation_parser.add_argument('input_file', nargs='?',
                                      help="First input mask file (default: stdin).")
        operation_parser.epilog = ("With one file and no --mask, use stdin as the first input "
                                   "and the file as the second. Use '-' for stdin on either side, but not both.")
        second_input = operation_parser.add_mutually_exclusive_group()
        second_input.add_argument('other_file', nargs='?', help="Second input mask file.")
        second_input.add_argument('--mask', help="A single .hcmask-format line instead of a second file.")
        operation_parser.set_defaults(func=mask_set_operation)
    for name, handler, description in (
        ('stats', stats, "Report mask counts, byte lengths, keyspaces, and expansion sizes."),
        ('filter', filter_masks, "Filter masks by byte length, keyspace, and explicit charset classes."),
        ('sort', sort_masks, "Sort and deduplicate masks by length, keyspace, or frequency."),
        ('compact', compact, "Losslessly combine component masks into inline custom charsets."),
    ):
        tool_parser = subparsers.add_parser(
            name, parents=[output_parser], help=description, description=description,
        )
        tool_parser.add_argument('input_file', nargs='?', help="Input mask file (default: stdin; '-' also uses stdin).")
        tool_parser.set_defaults(func=handler)
        if name == 'filter':
            tool_parser.add_argument('-m', '--min', type=nonnegative_int, default=0,
                                     help="Minimum byte length.")
            tool_parser.add_argument('-M', '--max', type=nonnegative_int, help="Maximum byte length.")
            tool_parser.add_argument('-l', '--length', type=nonnegative_int,
                                     help="Exact byte length; overrides --min and --max.")
            tool_parser.add_argument('--ks-min', type=keyspace_limit, default=0, help="Minimum keyspace.")
            tool_parser.add_argument('-K', '--ks-max', type=keyspace_limit, help="Maximum keyspace.")
            tool_parser.add_argument('--require', type=charset_classes, default=set(),
                                     help="Require all named classes, e.g. '?l?b'; resolves custom charsets.")
            tool_parser.add_argument('--exclude', type=charset_classes, default=set(),
                                     help="Exclude masks referencing any named class, e.g. b.")
        elif name == 'sort':
            tool_parser.add_argument('--by', choices=['length', 'keyspace', 'frequency'], default='keyspace',
                                     help="Sort key (default: keyspace; frequency sorts highest first).")
            tool_parser.add_argument('--reverse', action='store_true', help="Reverse the sort order.")
            tool_parser.add_argument('-c', '--counts', action='store_true',
                                     help="Read/write <mask> <count> entries; sum duplicate counts.")
        elif name == 'compact':
            tool_parser.epilog = ("Output follows the earliest contributing input mask; "
                                  "ties use lexicographic order. Nonadjacent merges can change exact order.")
            tool_parser.add_argument('--sort-by-count', action='store_true',
                                     help="Sort by descending merged count, with uncounted masks last. "
                                          "Equal counts keep the default output order.")
            tool_parser.add_argument('--optimal', action='store_true',
                                     help="Find a minimum-line token-rectangle cover (exponential time/memory). "
                                          "Default: fast one-position merging. Neither mode expands built-ins.")
    test_parser = subparsers.add_parser('test', help="Run the embedded unittest suite.")
    test_parser.set_defaults(func=run_tests)
    args = parser.parse_args(argv)
    if args.func is mask_set_operation:
        if args.mask is not None:
            if args.input_file is None:
                args.input_file = '-'
        elif args.other_file is None:
            if args.input_file in (None, '-'):
                parser.error(f"{args.command} requires a second input file or --mask")
            args.input_file, args.other_file = '-', args.input_file
        if args.input_file == args.other_file == '-':
            parser.error(f"{args.command} cannot read both inputs from stdin")
    if args.command in ('generate', 'hcmaskgen', 'filter'):
        if args.length is not None:
            args.min = args.max = args.length
        if args.max is not None and args.min > args.max:
            parser.error("--min cannot exceed --max")
        if args.command == 'filter' and args.ks_max is not None and args.ks_min > args.ks_max:
            parser.error("--ks-min cannot exceed --ks-max")
    try:
        args.func(args)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{parser.prog}: {error}\n")


if __name__ == "__main__":
    main()
