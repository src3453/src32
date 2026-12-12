"""Instruction scheduler for Extension D (doc/spec_CPU_dispatch.md).

`backend._Code` hands over one straight-line region at a time (it ends at a
label, a control transfer or an instruction that must stay in place). The
region is list-scheduled for the grouping rules and load-use stall of the
`dispatch` CPU, and every issue cycle of two or more instructions gets a
`DIS n` in front of it.

`DIS` is only a hint, so correctness rests on the order alone:
- register dependencies (true, anti, output) keep their order;
- memory accesses keep their order among themselves, since any of them may be
  MMIO; writes of SP count as accesses, so no access moves across a frame
  allocation or release, where an interrupt could overwrite it;
- a control transfer stays last, and anything not recognised here is a barrier.
"""
from __future__ import annotations

import re
from dataclasses import dataclass

_SP, _LR, _ORIGIN = 28, 31, 30
_ALU = {"ADD", "SUB", "AND", "OR", "XOR", "SLL", "SRL", "SLA", "SRA", "SLT", "SLTU"}
_MULTIPLY = {"MUL", "MULH", "DIV", "DIVU", "MOD"}
_LOADS = {"LD", "LDB", "LDH"}
_STORES = {"ST", "STB", "STH"}
_TRANSFERS = {"BEQ", "BNE", "JMP", "JAL", "JR", "JALR"}
_REGISTER = re.compile(r"\bR(\d+)\b")


@dataclass
class Node:
    line: object            # assembly text (without indent) or an abi2.Pseudo
    reads: frozenset = frozenset()
    writes: frozenset = frozenset()
    memory: bool = False    # ordered with the other memory accesses
    port: bool = False      # uses the one memory port of a cycle
    load: bool = False
    multiply: bool = False
    alone: bool = False     # never grouped
    last: bool = False      # ends the region
    barrier: bool = False   # keeps its place and ends the region
    fixup: object = None    # set on the first instruction of an address load
    glued: bool = False     # must directly follow the previous node


def decode(text: str) -> Node:
    """What the scheduler needs to know about one line of backend output."""
    mnemonic = text.split(None, 1)[0]
    registers = [int(number) for number in _REGISTER.findall(text)]
    node = Node(text)
    if "R!" in text:                        # PC-relative operand: cannot move
        node.barrier = node.alone = True
        return node
    if mnemonic in _ALU or mnemonic in _MULTIPLY or mnemonic == "ADDI":
        writes, reads = registers[:1], registers[1:]
        node.multiply = mnemonic in _MULTIPLY
    elif mnemonic in ("LDIL", "LDIH"):
        writes, reads = registers[:1], registers[:1]
    elif mnemonic in _LOADS:
        writes, reads = registers[:1], registers[1:]
        node.memory = node.port = node.load = True
    elif mnemonic in _STORES:
        writes, reads = [], registers
        node.memory = node.port = True
    elif mnemonic == "NOP":
        writes, reads = [], []
    elif mnemonic in _TRANSFERS:
        writes = [_LR] if mnemonic in ("JAL", "JALR") else []
        reads = registers
        node.last = True
    else:
        node.barrier = node.alone = True
        return node
    node.reads = frozenset(reads) - {0}
    node.writes = frozenset(writes) - {0}
    node.memory = node.memory or _SP in node.writes
    return node


def pseudo(line) -> Node:
    """A call ABI 2 pseudo (abi2.py). Its length is settled by relaxation, so
    it is never grouped; its long forms use R31 (and R12 for transfers)."""
    if line.kind in ("jump", "call"):
        return Node(line, reads=frozenset({_ORIGIN}), writes=frozenset({12, _LR}), alone=True, last=True)
    return Node(line, reads=frozenset({_ORIGIN}), writes=frozenset({line.register, _LR}) - {0},
                memory=line.register == _SP, alone=True)


def _edges(nodes):
    """predecessors[j] = {i: cycles that must separate i and j}."""
    predecessors = [{} for _ in nodes]

    def add(before, after, distance):
        if before != after:
            predecessors[after][before] = max(distance, predecessors[after].get(before, 0))

    writer, readers, memory = {}, {}, None
    for index, node in enumerate(nodes):
        for register in node.reads:
            if register in writer:
                add(writer[register], index, 2 if nodes[writer[register]].load else 1)
        for register in node.writes:
            if register in writer:
                add(writer[register], index, 1)
            for reader in readers.get(register, ()):
                add(reader, index, 0)
        for register in node.reads:
            readers.setdefault(register, []).append(index)
        for register in node.writes:
            writer[register], readers[register] = index, []
        if node.memory:
            if memory is not None:
                # Two accesses never share a cycle; an SP write may share one.
                add(memory, index, 1 if node.port and nodes[memory].port else 0)
            memory = index
        if node.last or node.barrier:
            for before in range(index):
                add(before, index, 0)
    # An address load is placed as one: its head waits for everything the
    # glued instructions wait for.
    head = 0
    for index, node in enumerate(nodes):
        if not node.glued:
            head = index
            continue
        for before, distance in predecessors[index].items():
            if before < head:
                add(before, head, distance)
    return predecessors


def schedule(nodes, width, loaded=frozenset()):
    """Returns (issue cycles as lists of nodes, registers loaded in the last
    one). `loaded` are the registers loaded in the cycle before the region."""
    predecessors = _edges(nodes)
    successors = [[] for _ in nodes]
    for after, before in enumerate(predecessors):
        for index, distance in before.items():
            successors[index].append((after, distance))
    height = [0] * len(nodes)       # longest path to the end of the region
    for index in reversed(range(len(nodes))):
        height[index] = max((height[after] + distance for after, distance in successors[index]), default=0)

    placed = {}                     # node index -> cycle
    pending = list(range(len(nodes)))
    cycles, cycle, forced = [], 0, None

    def ready(index):
        if nodes[index].glued and index != forced:
            return False
        if cycle == 0 and nodes[index].reads & loaded:
            return False
        return all(before in placed and placed[before] + distance <= cycle
                   for before, distance in predecessors[index].items())

    while pending:
        issued = []
        while len(issued) < width:
            if forced is not None:
                candidates = [forced] if not issued and ready(forced) else []
            else:
                candidates = [index for index in pending if ready(index)]
            if issued:
                port = any(nodes[i].port for i in issued)
                multiply = any(nodes[i].multiply for i in issued)
                candidates = [i for i in candidates if not (nodes[i].alone or nodes[i].port and port
                                                             or nodes[i].multiply and multiply)]
            if not candidates:
                break
            chosen = max(candidates, key=lambda index: (height[index], -index))
            issued.append(chosen)
            pending.remove(chosen)
            placed[chosen] = cycle
            follower = chosen + 1
            was_forced, forced = chosen == forced, None
            if follower < len(nodes) and nodes[follower].glued:
                forced = follower
            if was_forced or forced is not None or nodes[chosen].alone:
                break
        cycles.append([nodes[i] for i in issued])
        cycle += 1
    while cycles and not cycles[-1]:
        cycles.pop()
    last = frozenset().union(*(node.writes for node in cycles[-1] if node.load)) if cycles else loaded
    return cycles, last
