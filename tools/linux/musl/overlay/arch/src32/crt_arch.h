/* The kernel enters with SP at argc and every other register 0 (section 12.2). */
__asm__(
".text\n"
".global " START "\n"
".type " START ",%function\n"
START ":\n"
"	ADDI R1, R28, 0\n"
"	LDIH R12, %hi(" START "_c)\n"
"	LDIL R12, %lo(" START "_c)\n"
"	JR R12\n"
);
