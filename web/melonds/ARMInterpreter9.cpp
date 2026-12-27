// The interpreter compiled for the ARM9 alone: calls to the CPU are direct instead of virtual.
#include <stdio.h>
#include "NDS.h"
#include "DSi.h"
#include "ARM.h"

#define ARM ARMv5
#define ARMInterpreter ARMInterpreter9

#include "ARMInterpreter.cpp"
#include "ARMInterpreter_ALU.cpp"
#include "ARMInterpreter_Branch.cpp"
#include "ARMInterpreter_LoadStore.cpp"
