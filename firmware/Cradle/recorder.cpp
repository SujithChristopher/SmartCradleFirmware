// Recording hooks called by the controller at cycle start/end.
// STUB until plan 2 adds H.264 recording (fragmented MP4 chunks in the cycle folder).
#include "cradle.h"

void recorderStart(const char *dir) { Serial.printf("recorder: start in %s (not implemented yet)\n", dir); }
void recorderStop() { Serial.println("recorder: stop (not implemented yet)"); }
bool recorderOk() { return true; }
