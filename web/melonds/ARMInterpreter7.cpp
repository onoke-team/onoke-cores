// The interpreter compiled for the ARM7 alone: calls to the CPU are direct instead of virtual.
#include <stdio.h>
#include "NDS.h"
#include "DSi.h"
#include "ARM.h"

#define ARM ARMv4
#define ARMInterpreter ARMInterpreter7

#include "ARMInterpreter.cpp"
#include "ARMInterpreter_ALU.cpp"
#include "ARMInterpreter_Branch.cpp"
#include "ARMInterpreter_LoadStore.cpp"
