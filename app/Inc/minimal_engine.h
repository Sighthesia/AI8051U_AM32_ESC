/*
 * minimal_engine.h - standalone six-step sensorless motor engine.
 *
 * Production deliberately has no input protocol or armed state.  The engine
 * starts the validated phase sequence, captures BEMF edges, waits 30 electrical
 * degrees, and then lets the comparator drive commutation.
 */
#ifndef INC_MINIMAL_ENGINE_H_
#define INC_MINIMAL_ENGINE_H_

#include "nstdint.h"

extern void minimalEngineStart(void);
extern void minimalEngineTick(void);
extern void minimalEngineCommutationTimer(void);
extern void minimalEngineComparatorEdge(void);

#endif
