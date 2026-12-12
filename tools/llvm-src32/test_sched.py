"""The Extension D scheduler (sched.py): grouping, order constraints and the
address-load glue. Needs no LLVM."""
import unittest

import sched


def run(lines, width=2, loaded=frozenset(), glued=()):
    nodes = [sched.decode(line) for line in lines]
    for index in glued:
        nodes[index].glued = True
    cycles, last = sched.schedule(nodes, width, loaded)
    return [[node.line for node in cycle] for cycle in cycles], last


class SchedulerTests(unittest.TestCase):
    def test_independent_instructions_pair(self):
        cycles, _ = run(["ADDI R1, R0, 1", "ADDI R2, R0, 2", "ADDI R3, R0, 3"])
        self.assertEqual([len(c) for c in cycles], [2, 1])

    def test_a_consumer_is_moved_away_from_its_load(self):
        cycles, last = run(["LD R1, [R29+8]", "ADD R2, R1, R1", "ADDI R3, R0, 1", "ADDI R4, R0, 2"])
        self.assertEqual(cycles, [["LD R1, [R29+8]", "ADDI R3, R0, 1"], ["ADDI R4, R0, 2"], ["ADD R2, R1, R1"]])
        self.assertEqual(last, frozenset())

    def test_a_load_is_carried_into_the_next_region(self):
        _, last = run(["LD R1, [R29+8]"])
        self.assertEqual(last, {1})
        cycles, _ = run(["ADD R2, R1, R1", "ADDI R3, R0, 1"], loaded=last)
        self.assertEqual(cycles, [["ADDI R3, R0, 1"], ["ADD R2, R1, R1"]])

    def test_true_and_output_dependencies_split_but_anti_dependencies_do_not(self):
        self.assertEqual(len(run(["ADDI R1, R0, 5", "ADDI R2, R1, 1"])[0]), 2)
        self.assertEqual(len(run(["ADDI R1, R0, 5", "ADDI R1, R0, 6"])[0]), 2)
        self.assertEqual(run(["ADDI R2, R1, 0", "ADDI R1, R0, 9"])[0], [["ADDI R2, R1, 0", "ADDI R1, R0, 9"]])

    def test_memory_accesses_keep_their_order_and_one_port(self):
        lines = ["ADDI R1, R0, 1", "ST R1, [R29+8]", "LD R2, [R5+0]", "ST R6, [R7+0]"]
        cycles, _ = run(lines)
        order = [line for cycle in cycles for line in cycle]
        self.assertEqual([line for line in order if "[" in line], lines[1:])
        self.assertTrue(all(sum("[" in line for line in cycle) <= 1 for cycle in cycles))

    def test_no_access_moves_across_a_stack_pointer_write(self):
        lines = ["LD R25, [R29-4]", "ADD R28, R29, R0", "LD R31, [R28+4]", "LD R29, [R28+0]",
                 "ADDI R28, R28, 8", "JR R31"]
        order = [line for cycle in run(lines)[0] for line in cycle]
        self.assertEqual(order, lines)

    def test_barriers_and_transfers_stay_in_place(self):
        lines = ["ADDI R1, R0, 1", "ADDI R2, R0, 2", "MTSR 0x0, R3"]
        cycles, _ = run(lines)
        self.assertEqual(cycles[-1], ["MTSR 0x0, R3"])
        cycles, _ = run(["ADDI R1, R0, 1", "ADD R2, R1, R1", "ADDI R4, R0, 2", "BEQ R2, R0, done"])
        self.assertEqual(cycles[-1][-1], "BEQ R2, R0, done")
        self.assertFalse(sched.decode("JAL R!0").writes)
        self.assertTrue(sched.decode("JAL R!0").barrier)

    def test_an_address_load_stays_together(self):
        lines = ["ADDI R1, R0, 1", "LDIH R12, 0", "LDIL R12, 0", "ADDI R2, R0, 2", "ADDI R3, R0, 3"]
        for width in (2, 4):
            cycles, _ = run(lines, width, glued=(2,))
            order = [line for cycle in cycles for line in cycle]
            at = order.index("LDIH R12, 0")
            self.assertEqual(order[at + 1], "LDIL R12, 0")
            # No DIS can come between them: one ends a cycle, the other is alone.
            self.assertTrue(any(cycle[-1] == "LDIH R12, 0" for cycle in cycles))
            self.assertIn(["LDIL R12, 0"], cycles)

    def test_one_multiply_per_cycle(self):
        cycles, _ = run(["MUL R1, R2, R3", "MUL R4, R5, R6"])
        self.assertEqual(len(cycles), 2)


if __name__ == "__main__":
    unittest.main()
